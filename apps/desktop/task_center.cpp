#include "task_center.hpp"
#include "task_hover_popup.hpp"
#include "task_toast_overlay.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "result_grid.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDate>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QLabel>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace quesail::ui {
namespace {
using Icon = QuickActionIcon;

constexpr int kColTask = 0;
constexpr int kColState = 1;
constexpr int kColProgress = 2;
constexpr int kColDetail = 3;
constexpr int kColTime = 4;
constexpr int kColDuration = 5;
constexpr int kColActions = 6;
constexpr int kColCount = 7;

constexpr int kArtifactsRole = Qt::UserRole + 10;
constexpr int kTaskStateRole = Qt::UserRole + 11;
constexpr int kHasErrorRole = Qt::UserRole + 12;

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

QString stateText(TaskState state) {
    switch (state) {
    case TaskState::Queued: return QStringLiteral("排队中");
    case TaskState::Running: return QStringLiteral("进行中");
    case TaskState::Cancelling: return QStringLiteral("正在取消");
    case TaskState::Succeeded: return QStringLiteral("已完成");
    case TaskState::Failed: return QStringLiteral("失败");
    case TaskState::Cancelled: return QStringLiteral("已取消");
    }
    return {};
}

QString amount(qint64 value, TaskUnit unit) {
    if (unit == TaskUnit::Bytes) return QLocale().formattedDataSize(value);
    const auto count = QLocale().toString(value);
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

int percentage(const TaskInfo& info) {
    if (info.state == TaskState::Succeeded) return 100;
    if (info.progress.total <= 0) return 0;
    return int(std::clamp(100.0 * double(info.progress.done) / double(info.progress.total), 0.0, 100.0));
}

QString progressText(const TaskInfo& task) {
    const auto& progress = task.progress;
    if (progress.total > 0) {
        const QString range = amount(progress.done, progress.unit) + QStringLiteral(" / ") +
                              amount(progress.total, progress.unit);
        if (task.state == TaskState::Running)
            return QStringLiteral("%1% · %2").arg(percentage(task)).arg(range);
        return range;
    }
    if (progress.done > 0) return amount(progress.done, progress.unit);
    return task.active() ? progress.phase : QString{};
}

QStringList resolvedArtifacts(const TaskInfo& item) {
    if (!item.artifacts.isEmpty()) return item.artifacts;
    if (item.state == TaskState::Succeeded && !item.spec.output.isEmpty() &&
        QFileInfo::exists(item.spec.output))
        return {QFileInfo(item.spec.output).absoluteFilePath()};
    return {};
}

QString firstLine(const QString& text) {
    const QString trimmed = text.trimmed();
    const int nl = trimmed.indexOf(QLatin1Char('\n'));
    return nl >= 0 ? trimmed.left(nl).trimmed() : trimmed;
}

QString taskDetailSummary(const TaskInfo& task) {
    if (!task.error.isEmpty())
        return firstLine(task.error);
    const QStringList files = resolvedArtifacts(task);
    if (!files.isEmpty()) {
        const QString name = QFileInfo(files.first()).fileName();
        const QString base = name.isEmpty() ? QDir::toNativeSeparators(files.first()) : name;
        if (files.size() > 1)
            return base + quesail::trText(QStringLiteral(" 等 %1 个文件")).arg(files.size());
        return base;
    }
    if (task.active() && !task.progress.phase.isEmpty())
        return task.progress.phase;
    if (!task.detail.isEmpty())
        return firstLine(task.detail);
    if (!task.spec.scope.isEmpty())
        return task.spec.scope;
    return {};
}

QString taskFullToolTip(const TaskInfo& task) {
    QStringList lines;
    if (!task.spec.title.isEmpty())
        lines << task.spec.title;
    if (!task.spec.scope.isEmpty())
        lines << task.spec.scope;
    if (task.active() && !task.progress.phase.isEmpty())
        lines << task.progress.phase;
    if (!task.detail.isEmpty())
        lines << task.detail.left(2048);
    if (!task.error.isEmpty())
        lines << task.error.left(4096);
    for (const QString& path : resolvedArtifacts(task))
        lines << QDir::toNativeSeparators(path);
    if (lines.isEmpty())
        return {};
    return QStringLiteral("<qt>") + lines.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")) + QStringLiteral("</qt>");
}

QString submittedTimeText(const QDateTime& dt) {
    if (!dt.isValid()) return {};
    if (dt.date() == QDate::currentDate()) return dt.time().toString(QStringLiteral("HH:mm:ss"));
    return dt.toString(QStringLiteral("MM-dd HH:mm"));
}

QString taskElapsedText(const TaskInfo& task) {
    if (!task.submittedAt.isValid())
        return {};
    if (task.active())
        return quesail::formatElapsedDuration(
            qMax<qint64>(0, task.submittedAt.msecsTo(QDateTime::currentDateTime())), true);
    if (task.finishedAt.isValid())
        return quesail::formatElapsedDuration(
            qMax<qint64>(0, task.submittedAt.msecsTo(task.finishedAt)), false);
    return {};
}

QPoint eventPos(const QMouseEvent* event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
}

QPoint eventGlobalPos(const QMouseEvent* event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->globalPosition().toPoint();
#else
    return event->globalPos();
#endif
}

} // namespace

class TaskActionDelegate final : public QStyledItemDelegate {
public:
    enum ActionKind {
        None = 0,
        OpenFile = 1,
        OpenFolder = 2,
    };

    explicit TaskActionDelegate(QObject* parent = nullptr) : QStyledItemDelegate(parent) {}

    struct ButtonLayout {
        QRect fileRect;
        QRect folderRect;
    };

    static QString fileLabel() { return quesail::trText(QStringLiteral("打开文件")); }
    static QString folderLabel() { return quesail::trText(QStringLiteral("打开文件夹")); }

    static constexpr int kIconSize = 14;
    static constexpr int kBtnPadX = 8;
    static constexpr int kIconTextGap = 5;
    static constexpr int kBtnGap = 6;
    static constexpr int kCellMarginX = 10;
    static constexpr int kBtnHeight = 24;

    int buttonWidth(const QFontMetrics& fm, const QString& label) const {
        return kBtnPadX + kIconSize + kIconTextGap + fm.horizontalAdvance(label) + kBtnPadX;
    }

    int preferredColumnWidth(const QFont& font) const {
        const QFontMetrics fm(font);
        const int w1 = buttonWidth(fm, fileLabel());
        const int w2 = buttonWidth(fm, folderLabel());
        return kCellMarginX + w1 + kBtnGap + w2 + kCellMarginX + 8;
    }

    ButtonLayout layoutButtons(const QRect& cellRect, const QFont& font) const {
        const QFontMetrics fm(font);
        const int w1 = buttonWidth(fm, fileLabel());
        const int w2 = buttonWidth(fm, folderLabel());
        const int totalW = w1 + kBtnGap + w2;
        const int startX = cellRect.x() + std::max(kCellMarginX, (cellRect.width() - totalW) / 2);
        const int btnH = std::min(kBtnHeight, std::max(18, cellRect.height() - 8));
        const int y = cellRect.y() + (cellRect.height() - btnH) / 2;
        return {QRect(startX, y, w1, btnH), QRect(startX + w1 + kBtnGap, y, w2, btnH)};
    }

    ActionKind hitTest(const QRect& cellRect, const QPoint& pos, const QModelIndex& index, const QFont& font) const {
        if (!index.isValid() || index.data(kArtifactsRole).toStringList().isEmpty())
            return None;
        const auto buttons = layoutButtons(cellRect, font);
        if (buttons.fileRect.contains(pos))
            return OpenFile;
        if (buttons.folderRect.contains(pos))
            return OpenFolder;
        return None;
    }

    void setHovered(const QModelIndex& index, ActionKind action) {
        hoveredIndex_ = index;
        hoveredAction_ = action;
    }

    void setPressed(const QModelIndex& index, ActionKind action) {
        pressedIndex_ = index;
        pressedAction_ = action;
    }

    QModelIndex hoveredIndex() const { return hoveredIndex_; }
    ActionKind hoveredAction() const { return hoveredAction_; }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (!painter)
            return;
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QWidget* widget = option.widget;
        QStyle* style = widget ? widget->style() : QApplication::style();
        opt.text.clear();
        opt.icon = QIcon();
        style->drawPrimitive(QStyle::PE_PanelItemViewItem, &opt, painter, widget);

        const auto& c = quesail::activeThemeSpec().colors;
        const QStringList artifacts = index.data(kArtifactsRole).toStringList();
        if (artifacts.isEmpty()) {
            painter->save();
            painter->setPen(parseThemeColor(c.textMuted, parseThemeColor(c.textSecondary, Qt::gray)));
            painter->drawText(option.rect, Qt::AlignCenter, QStringLiteral("—"));
            painter->restore();
            return;
        }

        const auto buttons = layoutButtons(option.rect, opt.font);
        const auto drawPill = [&](const QRect& rect, Icon icon, const QString& label, ActionKind kind) {
            const bool hovered = hoveredIndex_.isValid() && hoveredIndex_ == index && hoveredAction_ == kind;
            const bool pressed = pressedIndex_.isValid() && pressedIndex_ == index && pressedAction_ == kind;
            QColor bg = parseThemeColor(c.bgSurface, option.palette.base().color());
            QColor border = parseThemeColor(c.border, option.palette.mid().color());
            QColor fg = parseThemeColor(c.textPrimary, option.palette.text().color());
            if (pressed || hovered) {
                bg = parseThemeColor(c.accentSoft, bg);
                if (pressed)
                    bg = bg.darker(106);
                border = parseThemeColor(c.accentBorder, border);
                fg = parseThemeColor(c.accentText, fg);
            }
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            QPainterPath path;
            path.addRoundedRect(QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
            painter->fillPath(path, bg);
            painter->setPen(QPen(border, 1.0));
            painter->drawPath(path);

            const int iconX = rect.x() + kBtnPadX;
            const int iconY = rect.y() + (rect.height() - kIconSize) / 2;
            const QPixmap pix = quickActionIcon(icon, false, fg).pixmap(kIconSize, kIconSize);
            painter->drawPixmap(iconX, iconY, pix);

            const QRect textRect(iconX + kIconSize + kIconTextGap, rect.y(),
                                 rect.right() - (iconX + kIconSize + kIconTextGap) - kBtnPadX + 1, rect.height());
            painter->setFont(opt.font);
            painter->setPen(fg);
            painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, label);
            painter->restore();
        };

        drawPill(buttons.fileRect, Icon::Document, fileLabel(), OpenFile);
        drawPill(buttons.folderRect, Icon::Open, folderLabel(), OpenFolder);
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex&) const override {
        return QSize(preferredColumnWidth(option.font), kBtnHeight + 10);
    }

private:
    QPersistentModelIndex hoveredIndex_;
    ActionKind hoveredAction_ = None;
    QPersistentModelIndex pressedIndex_;
    ActionKind pressedAction_ = None;
};

BackgroundTasks* backgroundTasksFor(const QWidget* widget) {
    for (; widget; widget = widget->parentWidget())
        if (auto* manager = widget->findChild<BackgroundTasks*>("backgroundTasks", Qt::FindDirectChildrenOnly))
            return manager;
    if (QApplication::instance()) {
        for (QWidget* top : QApplication::topLevelWidgets())
            if (auto* manager = top->findChild<BackgroundTasks*>("backgroundTasks", Qt::FindDirectChildrenOnly))
                return manager;
    }
    return nullptr;
}

void rememberTaskDialog(const QString& id, QDialog& dialog) {
    rememberTaskOrigin(id, &dialog, false);
}

void rememberTaskOrigin(const QString& id, QWidget* origin, bool keepFinished) {
    if (id.isEmpty() || !origin)
        return;
    for (auto* widget = origin; widget; widget = widget->parentWidget()) {
        if (auto* center = widget->findChild<TaskCenter*>("taskCenterController", Qt::FindDirectChildrenOnly)) {
            center->rememberOrigin(id, origin, keepFinished);
            return;
        }
    }
    if (QApplication::instance()) {
        for (QWidget* top : QApplication::topLevelWidgets()) {
            if (auto* center = top->findChild<TaskCenter*>("taskCenterController", Qt::FindDirectChildrenOnly)) {
                center->rememberOrigin(id, origin, keepFinished);
                return;
            }
        }
    }
}

class TaskListModel final : public QAbstractTableModel {
    QVector<TaskInfo> rows_;
public:
    explicit TaskListModel(QObject* parent) : QAbstractTableModel(parent) {}
    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : int(rows_.size()); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : kColCount; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal) return {};
        if (role == Qt::TextAlignmentRole)
            return int(section == kColActions ? Qt::AlignCenter : (Qt::AlignLeft | Qt::AlignVCenter));
        if (role != Qt::DisplayRole) return {};
        static const QStringList kHeaders = {
            QStringLiteral("任务"),
            QStringLiteral("状态"),
            QStringLiteral("进度"),
            QStringLiteral("详情 / 输出"),
            QStringLiteral("提交时间"),
            QStringLiteral("耗时"),
            QStringLiteral("操作")
        };
        const QString raw = kHeaders.value(section);
        return raw.isEmpty() ? QVariant{} : quesail::trText(raw);
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid()) return {};
        const auto& task = rows_.at(index.row());
        const auto& c = quesail::activeThemeSpec().colors;
        if (role == kArtifactsRole) return resolvedArtifacts(task);
        if (role == kTaskStateRole) return int(task.state);
        if (role == kHasErrorRole) return !task.error.isEmpty();
        if (role == Qt::DecorationRole && index.column() == kColTask)
            return quickActionIcon(Icon::Tasks, false, parseThemeColor(c.textSecondary, Qt::gray));
        if (role == Qt::DecorationRole && index.column() == kColState)
            return quickActionIcon(stateIcon(task.state), false, stateColor(task.state));
        if (role == Qt::ForegroundRole) {
            if (index.column() == kColState) return stateColor(task.state);
            if (index.column() == kColDetail)
                return task.error.isEmpty()
                    ? parseThemeColor(c.textSecondary, Qt::gray)
                    : parseThemeColor(c.danger, Qt::red);
            return {};
        }
        if (role == Qt::ToolTipRole && index.column() != kColActions)
            return taskFullToolTip(task);
        if (role != Qt::DisplayRole) return {};
        switch (index.column()) {
        case kColTask: return task.spec.title;
        case kColState: return quesail::trText(stateText(task.state));
        case kColProgress: return progressText(task);
        case kColDetail: return taskDetailSummary(task);
        case kColTime: return submittedTimeText(task.submittedAt);
        case kColDuration: return taskElapsedText(task);
        case kColActions: return QString{};
        }
        return {};
    }
    const TaskInfo* taskAt(int row) const {
        return row < 0 || row >= rows_.size() ? nullptr : &rows_.at(row);
    }
    QString idAt(int row) const {
        return row < 0 || row >= rows_.size() ? QString{} : rows_.at(row).id;
    }
    int indexOf(const QString& id) const {
        for (int row = 0; row < rows_.size(); ++row)
            if (rows_[row].id == id) return row;
        return -1;
    }
    void replace(QVector<TaskInfo> rows) {
        beginResetModel();
        rows_ = std::move(rows);
        endResetModel();
    }
    void update(int row, const TaskInfo& task) {
        rows_[row] = task;
        emit dataChanged(index(row, 0), index(row, kColCount - 1));
    }
    void refreshActiveDurations() {
        for (int row = 0; row < rows_.size(); ++row) {
            if (rows_.at(row).active())
                emit dataChanged(index(row, kColDuration), index(row, kColDuration), {Qt::DisplayRole});
        }
    }
};

TaskCenterPane::TaskCenterPane(QWidget* parent) : WorkspacePane(parent) {
    setObjectName(QStringLiteral("taskCenter"));
}

QJsonObject TaskCenterPane::sessionState() const {
    return QJsonObject{{QStringLiteral("kind"), QStringLiteral("taskCenter")}};
}

TaskCenter::TaskCenter(BackgroundTasks& tasks, QStatusBar& status, QWidget& window)
    : QObject(&window), tasks_(tasks), window_(window) {
    setObjectName("taskCenterController");
    entry_ = new PushButton(quesail::trText(QStringLiteral("后台任务")), &status);
    entry_->setObjectName("taskCenterButton");
    entry_->setProperty("tasksActive", false);
    entry_->setIconSize(QSize(15, 15));
    entry_->setFlat(true);
    entry_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    bindThemeRefresh(entry_, [this] {
        const auto c = quesail::activeThemeSpec().colors;
        const bool active = tasks_.activeCount() > 0;
        entry_->setIcon(quickActionIcon(QuickActionIcon::Tasks, false,
                                        QColor(active ? c.accentText : c.textSecondary)));
    });
    status.addPermanentWidget(entry_);

    hoverPopup_ = new TaskHoverPopup(tasks_, window_);
    hoverOpenTimer_.setSingleShot(true);
    hoverOpenTimer_.setInterval(180);
    hoverCloseTimer_.setSingleShot(true);
    hoverCloseTimer_.setInterval(260);
    liveDurationTimer_.setInterval(1000);
    connect(&liveDurationTimer_, &QTimer::timeout, this, [this] {
        if (!model_ || !isCenterVisible() || tasks_.activeCount() <= 0) {
            liveDurationTimer_.stop();
            return;
        }
        model_->refreshActiveDurations();
    });
    connect(&hoverOpenTimer_, &QTimer::timeout, this, [this] {
        if (entry_->isVisible() && !isCenterVisible() &&
            entry_->rect().contains(entry_->mapFromGlobal(QCursor::pos()))) {
            hoverPopup_->showAbove(entry_);
        }
    });
    connect(&hoverCloseTimer_, &QTimer::timeout, this, [this] {
        const QPoint gp = QCursor::pos();
        const bool onEntry = entry_->isVisible() && entry_->rect().contains(entry_->mapFromGlobal(gp));
        const bool onPopup = hoverPopup_->isVisible() && hoverPopup_->rect().contains(hoverPopup_->mapFromGlobal(gp));
        if (!onEntry && !onPopup) hoverPopup_->hide();
    });
    connect(hoverPopup_, &TaskHoverPopup::openDialogRequested, this, [this](const QString& taskId) {
        hoverOpenTimer_.stop();
        hoverCloseTimer_.stop();
        hoverPopup_->hide();
        showTask(taskId);
    });
    connect(hoverPopup_, &TaskHoverPopup::openArtifactRequested, this, [this](const QString& path, bool dir) {
        openArtifactPath(path, dir);
    });
    entry_->installEventFilter(this);
    hoverPopup_->installEventFilter(this);
    window_.installEventFilter(this);
    if (qApp) qApp->installEventFilter(this);

    connect(entry_, &QPushButton::clicked, this, [this] {
        hoverOpenTimer_.stop();
        hoverCloseTimer_.stop();
        hoverPopup_->hide();
        show();
    });
    connect(&tasks_, &BackgroundTasks::changed, this, [this](const QString& id) {
        refresh(id);
        if (toastOverlay_)
            toastOverlay_->onTaskChanged(id);
    });
    connect(&tasks_, &BackgroundTasks::finished, this, [this](const QString& id, const TaskResult&) {
        if (toastOverlay_)
            toastOverlay_->onTaskFinished(id);
    });

    toastOverlay_ = new TaskToastOverlay(tasks_, window_, status);
    toastOverlay_->setHasOriginResolver([this](const QString& tid) {
        return canRestoreOriginWindow(tasks_.info(tid));
    });
    connect(toastOverlay_, &TaskToastOverlay::cancelRequested, this, [this](const QString& tid) {
        tasks_.cancel(tid);
    });
    connect(toastOverlay_, &TaskToastOverlay::restoreOriginRequested, this, [this](const QString& tid) {
        reopenTask(tid);
    });
    connect(toastOverlay_, &TaskToastOverlay::inspectFailureRequested, this, [this](const QString& tid) {
        if (canRestoreOriginWindow(tasks_.info(tid)))
            reopenTask(tid);
        else
            showTaskDetails(tid);
    });
    connect(toastOverlay_, &TaskToastOverlay::openTaskCenterRequested, this, [this](const QString& tid) {
        showTask(tid);
    });
    connect(toastOverlay_, &TaskToastOverlay::openArtifactRequested, this,
            [this](const QString& tid, bool directory, const QPoint& pos) {
                openArtifactForTaskId(tid, directory, pos);
            });
    refresh({});
}

void TaskCenter::setPanePresenter(PanePresenter presenter) {
    panePresenter_ = std::move(presenter);
}

bool TaskCenter::isCenterVisible() const {
    return (pane_ && pane_->isVisible()) || (fallbackDialog_ && fallbackDialog_->isVisible());
}

QWidget* TaskCenter::menuAnchorParent() const {
    if (pane_) return pane_.data();
    if (fallbackDialog_) return fallbackDialog_.data();
    return &window_;
}

void TaskCenter::ensurePane() {
    if (pane_)
        return;
    pane_ = new TaskCenterPane(&window_);
    userResizedColumns_ = false;
    pressedActionIndex_ = QPersistentModelIndex{};
    pressedActionKind_ = 0;
    bindThemeRefresh(pane_, [this] {
        if (!pane_) return;
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        pane_->setPalette(buildThemePalette(spec));
        pane_->setStyleSheet(
            QStringLiteral(R"(
                QWidget#taskCenter { background:%1; color:%2; }
                QLabel#taskCenterHeading { font-size:21px; font-weight:650; color:%2; }
                QLabel#taskCenterCount { color:%3; }
                QLabel#taskCenterFeedback { color:%4; }
                QPushButton#restoreTaskWindow:enabled { color:%5; background:%6; border:1px solid %7; }
            )")
                .arg(c.bgCanvas, c.textPrimary, c.textSecondary, c.danger,
                     c.accentText, c.accentSoft, c.accentBorder));
        if (grid_ && grid_->viewport())
            grid_->viewport()->update();
    });
    auto* layout = new QVBoxLayout(pane_);
    layout->setContentsMargins(16, 14, 16, 12);
    layout->setSpacing(10);
    auto* heading = new QHBoxLayout;
    auto* glyph = new QLabel(pane_);
    glyph->setPixmap(quickActionIcon(Icon::Tasks, false).pixmap(22, 22));
    heading->addWidget(glyph);
    auto* title = new QLabel(quesail::trText(QStringLiteral("后台任务")), pane_);
    title->setObjectName("taskCenterHeading");
    heading->addWidget(title);
    heading->addStretch();
    count_ = new QLabel(pane_);
    count_->setObjectName("taskCenterCount");
    heading->addWidget(count_);
    layout->addLayout(heading);

    grid_ = new ObjectGrid(pane_);
    grid_->setObjectName("backgroundTaskList");
    model_ = new TaskListModel(grid_);
    grid_->setModel(model_);
    actionDelegate_ = new TaskActionDelegate(grid_);
    grid_->setItemDelegateForColumn(kColActions, actionDelegate_);
    grid_->setMouseTracking(true);
    grid_->viewport()->setMouseTracking(true);
    grid_->viewport()->installEventFilter(this);
    grid_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    grid_->setSelectionBehavior(QAbstractItemView::SelectRows);
    grid_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid_->setContextMenuPolicy(Qt::CustomContextMenu);
    grid_->verticalHeader()->hide();
    grid_->verticalHeader()->setDefaultSectionSize(36);
    grid_->setIconSize(QSize(15, 15));
    grid_->setAlternatingRowColors(true);
    grid_->horizontalHeader()->setStretchLastSection(false);
    grid_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    connect(grid_->horizontalHeader(), &QHeaderView::sectionResized, this, [this](int, int, int) {
        if (!applyingAutoFit_)
            userResizedColumns_ = true;
    });
    connect(grid_->horizontalHeader(), &QHeaderView::sectionDoubleClicked, this, [this](int) {
        userResizedColumns_ = false;
        fitColumns();
    });
    layout->addWidget(grid_, 1);

    feedback_ = new QLabel(pane_);
    feedback_->setObjectName("taskCenterFeedback");
    feedback_->setWordWrap(true);
    feedback_->setTextFormat(Qt::PlainText);
    layout->addWidget(feedback_);
    feedback_->hide();

    auto* actions = new QHBoxLayout;
    reopen_ = new PushButton(quesail::trText(QStringLiteral("恢复任务窗口")), pane_);
    reopen_->setObjectName("restoreTaskWindow");
    stop_ = new PushButton(quesail::trText(QStringLiteral("取消任务")), pane_);
    stop_->setObjectName("cancelBackgroundTask");
    openFile_ = new PushButton(quesail::trText(QStringLiteral("打开文件")), pane_);
    openFile_->setObjectName("openTaskFile");
    openFolder_ = new PushButton(quesail::trText(QStringLiteral("打开所在文件夹")), pane_);
    openFolder_->setObjectName("openTaskFolder");
    delete_ = new PushButton(quesail::trText(QStringLiteral("删除任务")), pane_);
    delete_->setObjectName("deleteBackgroundTask");
    clear_ = new PushButton(quesail::trText(QStringLiteral("清除已结束任务")), pane_);
    clear_->setObjectName("clearFinishedTasks");
    reopen_->setIcon(quickActionIcon(Icon::Unfold, false));
    stop_->setIcon(quickActionIcon(Icon::Stop, false));
    openFile_->setIcon(quickActionIcon(Icon::Document, false));
    openFolder_->setIcon(quickActionIcon(Icon::Open, false));
    delete_->setIcon(quickActionIcon(Icon::Remove, false));
    clear_->setIcon(quickActionIcon(Icon::Erase, false));
    for (auto* button : {reopen_.data(), stop_.data(), openFile_.data(), openFolder_.data()}) actions->addWidget(button);
    actions->addStretch();
    actions->addWidget(delete_);
    actions->addWidget(clear_);
    layout->addLayout(actions);

    connect(grid_->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this] { refreshSelection(); });
    connect(grid_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { refreshSelection(); });
    connect(grid_, &QTableView::doubleClicked, this, [this](const QModelIndex& idx) {
        if (idx.column() == kColActions)
            return;
        if (reopen_ && reopen_->isEnabled()) reopen();
        else if (openFile_ && openFile_->isEnabled()) openArtifact(false);
    });
    connect(grid_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        if (!grid_ || !grid_->selectionModel()) return;
        const auto idx = grid_->indexAt(pos);
        if (idx.isValid() && !grid_->selectionModel()->isSelected(idx))
            grid_->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        if (selectedIds().isEmpty()) return;
        QWidget* anchor = menuAnchorParent();
        ContextMenu menu(anchor);
        menu.setObjectName(QStringLiteral("taskCenterContextMenu"));
        auto* actReopen = addIconAction(menu, Icon::Unfold, reopen_ ? reopen_->text() : QStringLiteral("恢复任务窗口"), this, [this] { reopen(); });
        actReopen->setEnabled(reopen_ && reopen_->isEnabled());
        auto* actStop = addIconAction(menu, Icon::Stop, QStringLiteral("取消任务"), this, [this] { tasks_.cancel(selectedId()); });
        actStop->setEnabled(stop_ && stop_->isEnabled());
        menu.addSeparator();
        auto* actFile = addIconAction(menu, Icon::Document, QStringLiteral("打开文件"), this, [this] { openArtifact(false); });
        actFile->setEnabled(openFile_ && openFile_->isEnabled());
        auto* actFolder = addIconAction(menu, Icon::Open, QStringLiteral("打开所在文件夹"), this, [this] { openArtifact(true); });
        actFolder->setEnabled(openFolder_ && openFolder_->isEnabled());
        menu.addSeparator();
        auto* actDelete = addIconAction(menu, Icon::Remove, QStringLiteral("删除任务"), this, [this] { deleteSelected(); });
        actDelete->setEnabled(delete_ && delete_->isEnabled());
        menu.execAt(grid_->viewport()->mapToGlobal(pos), anchor);
    });
    auto* deleteKey = new QShortcut(QKeySequence::Delete, grid_);
    connect(deleteKey, &QShortcut::activated, this, [this] { deleteSelected(); });
    auto* backspaceKey = new QShortcut(QKeySequence(Qt::Key_Backspace), grid_);
    connect(backspaceKey, &QShortcut::activated, this, [this] { deleteSelected(); });
    connect(reopen_, &QPushButton::clicked, this, [this] { reopen(); });
    connect(stop_, &QPushButton::clicked, this, [this] { tasks_.cancel(selectedId()); });
    connect(openFile_, &QPushButton::clicked, this, [this] { openArtifact(false); });
    connect(openFolder_, &QPushButton::clicked, this, [this] { openArtifact(true); });
    connect(delete_, &QPushButton::clicked, this, [this] { deleteSelected(); });
    connect(clear_, &QPushButton::clicked, &tasks_, &BackgroundTasks::clearFinished);
    pane_->installEventFilter(this);
    connect(pane_, &QObject::destroyed, this, [this] {
        pressedActionIndex_ = QPersistentModelIndex{};
        pressedActionKind_ = 0;
        updateToastSuppression();
    });
    if (!panePresenter_) {
        fallbackDialog_ = new Dialog(&window_);
        fallbackDialog_->setWindowTitle(quesail::trText(QStringLiteral("后台任务")));
        fallbackDialog_->setWindowModality(Qt::NonModal);
        fallbackDialog_->resize(1080, 600);
        fallbackDialog_->setMinimumSize(780, 440);
        auto* dlgLayout = new QVBoxLayout(fallbackDialog_);
        dlgLayout->setContentsMargins(0, 0, 0, 0);
        dlgLayout->setSpacing(0);
        dlgLayout->addWidget(pane_);
        fallbackDialog_->installEventFilter(this);
    }
}

bool TaskCenter::eventFilter(QObject* watched, QEvent* event) {
    if (!event) return QObject::eventFilter(watched, event);
    if (pane_ && watched == pane_ && event->type() == QEvent::LanguageChange) {
        retranslate();
    } else if (pane_ && watched == pane_ && event->type() == QEvent::Resize) {
        if (!userResizedColumns_)
            fitColumns();
    } else if (grid_ && watched == grid_->viewport() && actionDelegate_) {
        auto updateHover = [&](const QPoint& pos) {
            const QModelIndex idx = grid_->indexAt(pos);
            TaskActionDelegate::ActionKind kind = TaskActionDelegate::None;
            if (idx.isValid() && idx.column() == kColActions)
                kind = actionDelegate_->hitTest(grid_->visualRect(idx), pos, idx, grid_->font());
            const QModelIndex prevIdx = actionDelegate_->hoveredIndex();
            const auto prevKind = actionDelegate_->hoveredAction();
            const QModelIndex newIdx = kind == TaskActionDelegate::None ? QModelIndex{} : idx;
            if (prevIdx != newIdx || prevKind != kind) {
                actionDelegate_->setHovered(newIdx, kind);
                if (prevIdx.isValid())
                    grid_->viewport()->update(grid_->visualRect(prevIdx));
                if (newIdx.isValid() && newIdx != prevIdx)
                    grid_->viewport()->update(grid_->visualRect(newIdx));
                grid_->viewport()->setCursor(kind == TaskActionDelegate::None ? Qt::ArrowCursor : Qt::PointingHandCursor);
            }
            return std::pair{idx, kind};
        };
        switch (event->type()) {
        case QEvent::MouseMove: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            updateHover(eventPos(mouse));
            break;
        }
        case QEvent::Leave: {
            const QModelIndex prevIdx = actionDelegate_->hoveredIndex();
            actionDelegate_->setHovered({}, TaskActionDelegate::None);
            if (prevIdx.isValid())
                grid_->viewport()->update(grid_->visualRect(prevIdx));
            grid_->viewport()->setCursor(Qt::ArrowCursor);
            break;
        }
        case QEvent::MouseButtonPress: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                const auto [idx, kind] = updateHover(eventPos(mouse));
                if (idx.isValid() && kind != TaskActionDelegate::None) {
                    grid_->selectionModel()->setCurrentIndex(
                        model_->index(idx.row(), 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                    pressedActionIndex_ = idx;
                    pressedActionKind_ = int(kind);
                    actionDelegate_->setPressed(idx, kind);
                    grid_->viewport()->update(grid_->visualRect(idx));
                    return true;
                }
            }
            break;
        }
        case QEvent::MouseButtonDblClick: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                const auto [idx, kind] = updateHover(eventPos(mouse));
                if (idx.isValid() && kind != TaskActionDelegate::None)
                    return true;
            }
            break;
        }
        case QEvent::MouseButtonRelease: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton && pressedActionIndex_.isValid()) {
                const QModelIndex pressedIdx = pressedActionIndex_;
                const auto pressedKind = static_cast<TaskActionDelegate::ActionKind>(pressedActionKind_);
                pressedActionIndex_ = QPersistentModelIndex{};
                pressedActionKind_ = 0;
                actionDelegate_->setPressed({}, TaskActionDelegate::None);
                grid_->viewport()->update(grid_->visualRect(pressedIdx));
                const auto [idx, kind] = updateHover(eventPos(mouse));
                if (idx == pressedIdx && kind == pressedKind) {
                    openArtifactForRow(idx.row(), kind == TaskActionDelegate::OpenFolder, eventGlobalPos(mouse));
                }
                return true;
            }
            break;
        }
        case QEvent::ToolTip: {
            auto* help = static_cast<QHelpEvent*>(event);
            const QModelIndex idx = grid_->indexAt(help->pos());
            if (idx.isValid() && idx.column() == kColActions) {
                const auto kind = actionDelegate_->hitTest(grid_->visualRect(idx), help->pos(), idx, grid_->font());
                if (kind == TaskActionDelegate::OpenFile) {
                    QToolTip::showText(help->globalPos(), quesail::trText(QStringLiteral("打开文件")), grid_->viewport());
                } else if (kind == TaskActionDelegate::OpenFolder) {
                    QToolTip::showText(help->globalPos(), quesail::trText(QStringLiteral("打开所在文件夹")), grid_->viewport());
                } else {
                    QToolTip::hideText();
                    help->ignore();
                }
                return true;
            }
            break;
        }
        default:
            break;
        }
    } else if (watched == entry_) {
        if (event->type() == QEvent::Enter) {
            hoverCloseTimer_.stop();
            if (!isCenterVisible()) hoverOpenTimer_.start();
        } else if (event->type() == QEvent::Leave) {
            hoverOpenTimer_.stop();
            hoverCloseTimer_.start();
        }
    } else if (watched == hoverPopup_) {
        if (event->type() == QEvent::Enter) {
            hoverCloseTimer_.stop();
        } else if (event->type() == QEvent::Leave) {
            hoverOpenTimer_.stop();
            hoverCloseTimer_.start();
        } else if (event->type() == QEvent::Show || event->type() == QEvent::Hide) {
            updateToastSuppression();
        }
    } else if (((pane_ && watched == pane_) || (fallbackDialog_ && watched == fallbackDialog_)) &&
               (event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
        updateToastSuppression();
    } else if (watched == &window_ && event->type() == QEvent::Hide) {
        hoverOpenTimer_.stop();
        hoverCloseTimer_.stop();
        if (hoverPopup_) hoverPopup_->hide();
    } else if (watched == qApp && event->type() == QEvent::ApplicationStateChange &&
               qApp->applicationState() != Qt::ApplicationActive) {
        hoverOpenTimer_.stop();
        hoverCloseTimer_.stop();
        if (hoverPopup_) hoverPopup_->hide();
    }
    return QObject::eventFilter(watched, event);
}

void TaskCenter::retranslate() {
    refresh({});
    fitColumns();
    if (toastOverlay_)
        toastOverlay_->retranslate();
}

void TaskCenter::show() {
    showTask({});
}

void TaskCenter::showTask(const QString& selectTaskId) {
    hoverOpenTimer_.stop();
    hoverCloseTimer_.stop();
    if (hoverPopup_) hoverPopup_->hide();
    ensurePane();
    refresh({});
    if (!selectTaskId.isEmpty() && model_ && grid_ && grid_->selectionModel()) {
        const int row = model_->indexOf(selectTaskId);
        if (row >= 0)
            grid_->selectionModel()->setCurrentIndex(
                model_->index(row, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
    if (panePresenter_) {
        panePresenter_(pane_.data());
    } else if (fallbackDialog_) {
        fallbackDialog_->show();
        fallbackDialog_->raise();
        fallbackDialog_->activateWindow();
    }
    if (!userResizedColumns_ && pane_) {
        fitColumns();
        QTimer::singleShot(0, pane_, [this] {
            if (pane_ && !userResizedColumns_)
                fitColumns();
        });
    }
    updateToastSuppression();
}

void TaskCenter::rememberDialog(const QString& id, QDialog& details, bool keepFinished) {
    rememberOrigin(id, &details, keepFinished);
}

void TaskCenter::rememberOrigin(const QString& id, QWidget* origin, bool keepFinished,
                                std::function<void()> activator) {
    if (id.isEmpty())
        return;
    TaskOrigin entry;
    if (auto* dlg = qobject_cast<QDialog*>(origin))
        entry.dialog = dlg;
    else
        entry.workspacePane = origin;
    entry.activator = std::move(activator);
    entry.keepFinished = keepFinished;
    dialogs_.insert(id, std::move(entry));
    refreshSelection();
}

void TaskCenter::registerOriginRestorer(const QString& originKind, OriginRestorer restorer) {
    if (originKind.trimmed().isEmpty())
        return;
    if (restorer)
        restorers_.insert(originKind.trimmed(), std::move(restorer));
    else
        restorers_.remove(originKind.trimmed());
    refreshSelection();
}

bool TaskCenter::canRestoreOriginWindow(const TaskInfo* item) const {
    if (!item)
        return false;
    const auto window = dialogs_.value(item->id);
    if (window.hasTarget() && (item->active() || window.keepFinished))
        return true;
    return !item->spec.originKind.isEmpty() && restorers_.contains(item->spec.originKind);
}

QString TaskCenter::selectedId() const { return (model_ && grid_) ? model_->idAt(grid_->currentIndex().row()) : QString{}; }

QStringList TaskCenter::selectedIds() const {
    QStringList ids;
    if (!grid_ || !model_ || !grid_->selectionModel()) return ids;
    for (const auto& idx : grid_->selectionModel()->selectedRows(0)) {
        const QString id = model_->idAt(idx.row());
        if (!id.isEmpty()) ids << id;
    }
    if (ids.isEmpty()) {
        const QString cur = selectedId();
        if (!cur.isEmpty()) ids << cur;
    }
    return ids;
}

QStringList TaskCenter::deletableSelectedIds() const {
    QStringList out;
    for (const auto& id : selectedIds()) {
        if (const auto* item = tasks_.info(id); item && !item->active())
            out << id;
    }
    return out;
}

void TaskCenter::deleteSelected() {
    const QStringList ids = deletableSelectedIds();
    if (!ids.isEmpty()) tasks_.removeTasks(ids);
}

void TaskCenter::fitColumns() {
    if (!grid_ || !model_ || !actionDelegate_)
        return;
    applyingAutoFit_ = true;
    const auto guard = qScopeGuard([this] { applyingAutoFit_ = false; });

    quesail::ui::autoFitGridColumns(grid_, 420, 76, 200);
    // Add decoration icon breathing room for Task and State columns.
    grid_->setColumnWidth(kColTask, std::min(420, grid_->columnWidth(kColTask) + 24));
    grid_->setColumnWidth(kColState, std::min(420, grid_->columnWidth(kColState) + 24));
    const int actionMin = actionDelegate_->preferredColumnWidth(grid_->font());
    grid_->setColumnWidth(kColActions, std::max(grid_->columnWidth(kColActions), actionMin));

    const int viewportW = grid_->viewport()->width();
    if (viewportW > 0) {
        int totalW = 0;
        for (int col = 0; col < kColCount; ++col)
            totalW += grid_->columnWidth(col);
        const int slack = viewportW - totalW - 2;
        if (slack > 0) {
            const int detailExtra = (slack * 6) / 10;
            const int taskExtra = slack - detailExtra;
            grid_->setColumnWidth(kColDetail, grid_->columnWidth(kColDetail) + detailExtra);
            grid_->setColumnWidth(kColTask, grid_->columnWidth(kColTask) + taskExtra);
        }
    }
}

void TaskCenter::refresh(const QString& id) {
    const int active = tasks_.activeCount();
    const bool hasActive = active > 0;
    if (entry_->property("tasksActive").toBool() != hasActive) {
        entry_->setProperty("tasksActive", hasActive);
        entry_->style()->unpolish(entry_);
        entry_->style()->polish(entry_);
        const auto c = quesail::activeThemeSpec().colors;
        entry_->setIcon(quickActionIcon(QuickActionIcon::Tasks, false,
                                        QColor(hasActive ? c.accentText : c.textSecondary)));
    }
    entry_->setText(active ? quesail::trText(QStringLiteral("后台任务 · %1")).arg(active) : quesail::trText(QStringLiteral("后台任务")));
    entry_->setToolTip(active ? quesail::trText(QString("%1 项后台任务正在处理")).arg(active) : quesail::trText(QStringLiteral("查看后台任务")));

    if (!pane_ || !grid_ || !model_) {
        if (!id.isEmpty()) {
            if (const auto* item = tasks_.info(id); item && !item->active() && !dialogs_.value(id).keepFinished)
                dialogs_.remove(id);
        } else {
            for (auto it = dialogs_.begin(); it != dialogs_.end();) {
                if (it->hasTarget() && tasks_.info(it.key())) { ++it; continue; }
                if (it->dialog && it->keepFinished) it->dialog->deleteLater();
                it = dialogs_.erase(it);
            }
        }
        if (hoverPopup_ && hoverPopup_->isVisible()) hoverPopup_->refresh();
        return;
    }

    const auto selected = selectedId();
    const auto* task = tasks_.info(id);
    const int row = model_->indexOf(id);
    if (task && row >= 0) {
        const auto* prev = model_->taskAt(row);
        const bool contentChanged = !prev || prev->state != task->state ||
            prev->spec.title != task->spec.title ||
            prev->artifacts != task->artifacts ||
            prev->detail != task->detail ||
            prev->error != task->error ||
            prev->progress.phase != task->progress.phase;
        model_->update(row, *task);
        if (!task->active() && !dialogs_.value(id).keepFinished) dialogs_.remove(id);
        count_->setText(quesail::trText(QString("%1 项进行中 / %2 项任务")).arg(active).arg(model_->rowCount()));
        if (id == selected) refreshSelection();
        if (contentChanged && !userResizedColumns_)
            fitColumns();
        clear_->setEnabled(model_->rowCount() > active);
        syncLiveDurationTimer();
        if (hoverPopup_ && hoverPopup_->isVisible()) hoverPopup_->refresh();
        return;
    }

    const QSignalBlocker hold(grid_->selectionModel());
    model_->replace(tasks_.history());
    for (auto it = dialogs_.begin(); it != dialogs_.end();) {
        if (it->hasTarget() && tasks_.info(it.key())) { ++it; continue; }
        if (it->dialog && it->keepFinished) it->dialog->deleteLater();
        it = dialogs_.erase(it);
    }
    const int selectedRow = model_->indexOf(selected);
    if (model_->rowCount())
        grid_->selectionModel()->setCurrentIndex(
            model_->index(std::max(0, selectedRow), 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    clear_->setEnabled(model_->rowCount() > active);
    count_->setText(quesail::trText(QString("%1 项进行中 / %2 项任务")).arg(active).arg(model_->rowCount()));
    if (!userResizedColumns_)
        fitColumns();
    refreshSelection();
    syncLiveDurationTimer();
    if (hoverPopup_ && hoverPopup_->isVisible()) hoverPopup_->refresh();
}

void TaskCenter::refreshSelection() {
    if (!openFile_ || !openFolder_ || !delete_ || !stop_ || !reopen_)
        return;
    const auto id = selectedId();
    const auto* item = tasks_.info(id);
    const bool running = item && item->active();
    const bool hasArtifacts = item && !resolvedArtifacts(*item).isEmpty();
    openFile_->setEnabled(hasArtifacts);
    openFolder_->setEnabled(hasArtifacts);
    delete_->setEnabled(!deletableSelectedIds().isEmpty());
    stop_->setEnabled(running && item->state != TaskState::Cancelling);
    const bool canWindow = canRestoreOriginWindow(item);
    const bool canDetails = item && (item->state == TaskState::Failed ||
                                     !item->detail.trimmed().isEmpty() ||
                                     !item->error.trimmed().isEmpty() ||
                                     !resolvedArtifacts(*item).isEmpty());
    reopen_->setEnabled(canWindow || canDetails);
    reopen_->setText(canWindow
                         ? quesail::trText(QStringLiteral("恢复任务窗口"))
                         : quesail::trText(QStringLiteral("查看详情")));
}

void TaskCenter::showFeedback(const QString& message) {
    if (!feedback_)
        return;
    if (message.isEmpty()) {
        feedback_->clear();
        feedback_->hide();
        return;
    }
    feedback_->setText(message);
    feedback_->show();
}

void TaskCenter::openArtifact(bool directory) {
    if (!grid_) return;
    openArtifactForRow(grid_->currentIndex().row(), directory);
}

void TaskCenter::openArtifactForRow(int row, bool directory, const QPoint& globalMenuAnchor) {
    if (!model_) return;
    openArtifactForTaskId(model_->idAt(row), directory, globalMenuAnchor);
}

void TaskCenter::openArtifactForTaskId(const QString& taskId, bool directory, const QPoint& globalMenuAnchor) {
    const auto* item = tasks_.info(taskId);
    const QStringList files = item ? resolvedArtifacts(*item) : QStringList{};
    if (files.isEmpty())
        return;
    if (files.size() == 1 || globalMenuAnchor.isNull()) {
        openArtifactPath(files.first(), directory);
        return;
    }
    QWidget* anchor = menuAnchorParent();
    ContextMenu menu(anchor);
    menu.setObjectName(QStringLiteral("taskCenterArtifactsMenu"));
    for (const QString& path : files) {
        const QString name = QFileInfo(path).fileName();
        auto* action = menu.addAction(name.isEmpty() ? QDir::toNativeSeparators(path) : name);
        action->setToolTip(QDir::toNativeSeparators(path));
        connect(action, &QAction::triggered, this, [this, path, directory] {
            openArtifactPath(path, directory);
        });
    }
    menu.execAt(globalMenuAnchor, anchor);
}

void TaskCenter::showTaskFailureDetails(const QString& taskId) {
    showTaskDetails(taskId);
}

void TaskCenter::showTaskDetails(const QString& taskId) {
    const auto* item = tasks_.info(taskId);
    if (!item)
        return;
    const bool isFailed = item->state == TaskState::Failed;
    auto* dlg = new Dialog(&window_);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setObjectName(QStringLiteral("taskFailureDetailDialog"));
    dlg->setWindowTitle(isFailed
                            ? quesail::trText(QStringLiteral("任务失败详情"))
                            : quesail::trText(QStringLiteral("任务详情")));
    dlg->resize(600, 340);

    auto* root = new QVBoxLayout(dlg);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* heading = new QLabel(item->spec.title, dlg);
    heading->setProperty("i18nSkip", true);
    QFont hf = heading->font();
    hf.setBold(true);
    heading->setFont(hf);
    root->addWidget(heading);

    QStringList meta;
    if (!item->spec.scope.isEmpty())
        meta << item->spec.scope;
    if (item->submittedAt.isValid() && item->finishedAt.isValid()) {
        const qint64 elapsedMs = qMax<qint64>(0, item->submittedAt.msecsTo(item->finishedAt));
        meta << quesail::trText(QStringLiteral("耗时 %1")).arg(quesail::formatElapsedDuration(elapsedMs));
    }
    if (!meta.isEmpty()) {
        auto* metaLabel = new QLabel(meta.join(QStringLiteral(" · ")), dlg);
        metaLabel->setObjectName(QStringLiteral("muted"));
        metaLabel->setProperty("i18nSkip", true);
        root->addWidget(metaLabel);
    }

    QStringList bodyParts;
    if (!item->error.trimmed().isEmpty())
        bodyParts << item->error;
    if (!item->detail.trimmed().isEmpty())
        bodyParts << item->detail;
    const QStringList files = resolvedArtifacts(*item);
    if (!files.isEmpty())
        bodyParts << files.join(QLatin1Char('\n'));
    const QString fullText = bodyParts.isEmpty()
        ? (isFailed ? quesail::trText(QStringLiteral("任务执行失败")) : quesail::trText(QStringLiteral("任务详情")))
        : bodyParts.join(QStringLiteral("\n\n"));
    auto* detailEdit = new QPlainTextEdit(dlg);
    detailEdit->setReadOnly(true);
    detailEdit->setProperty("i18nSkip", true);
    detailEdit->setPlainText(fullText);
    root->addWidget(detailEdit, 1);

    if (!item->failedSqlExport.isEmpty()) {
        auto* sqlPathLabel = new QLabel(
            quesail::trText(QStringLiteral("失败 SQL 已导出至：%1")).arg(QDir::toNativeSeparators(item->failedSqlExport)),
            dlg);
        sqlPathLabel->setWordWrap(true);
        sqlPathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        root->addWidget(sqlPathLabel);
    }

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto* copyBtn = new PushButton(quesail::trText(QStringLiteral("复制错误信息")), dlg);
    auto* centerBtn = new PushButton(quesail::trText(QStringLiteral("打开任务中心")), dlg);
    auto* closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), dlg);
    closeBtn->setDefault(true);
    buttons->addWidget(copyBtn);
    buttons->addWidget(centerBtn);
    buttons->addWidget(closeBtn);
    root->addLayout(buttons);

    connect(copyBtn, &QPushButton::clicked, dlg, [fullText] {
        if (auto* cb = QApplication::clipboard())
            cb->setText(fullText);
    });
    connect(centerBtn, &QPushButton::clicked, dlg, [this, dlg, taskId] {
        dlg->accept();
        showTask(taskId);
    });
    connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::accept);
    dlg->show();
}

void TaskCenter::syncLiveDurationTimer() {
    if (isCenterVisible() && model_ && tasks_.activeCount() > 0) {
        if (!liveDurationTimer_.isActive())
            liveDurationTimer_.start();
    } else {
        liveDurationTimer_.stop();
    }
}

void TaskCenter::updateToastSuppression() {
    syncLiveDurationTimer();
    if (!toastOverlay_)
        return;
    const bool suppressed = (hoverPopup_ && hoverPopup_->isVisible()) || isCenterVisible();
    toastOverlay_->setSuppressed(suppressed);
}

void TaskCenter::openArtifactPath(const QString& path, bool directory) {
    if (path.isEmpty()) return;
    const QFileInfo info(path);
    const QString target = directory && !info.isDir() ? info.absolutePath() : info.absoluteFilePath();
    if (!QFileInfo::exists(target) || !QDesktopServices::openUrl(QUrl::fromLocalFile(target))) {
        showFeedback(quesail::trText(QStringLiteral("无法打开结果位置：%1")).arg(QDir::toNativeSeparators(target)));
        return;
    }
    showFeedback({});
}

void TaskCenter::reopen() {
    reopenTask(selectedId());
}

void TaskCenter::reopenTask(const QString& taskId) {
    const auto origin = dialogs_.value(taskId);
    if (origin.activator) {
        window_.showNormal();
        window_.raise();
        window_.activateWindow();
        origin.activator();
        return;
    }
    if (origin.dialog) {
        origin.dialog->showNormal();
        origin.dialog->raise();
        origin.dialog->activateWindow();
        return;
    }
    if (origin.workspacePane) {
        QWidget* target = origin.workspacePane.data();
        for (QWidget* cur = target; cur; cur = cur->parentWidget()) {
            if (auto* tabs = qobject_cast<QTabWidget*>(cur)) {
                for (int i = 0; i < tabs->count(); ++i) {
                    if (tabs->widget(i) == target || tabs->widget(i)->isAncestorOf(target)) {
                        tabs->setCurrentIndex(i);
                        break;
                    }
                }
                break;
            }
        }
        window_.showNormal();
        window_.raise();
        window_.activateWindow();
        return;
    }
    if (const auto* item = tasks_.info(taskId)) {
        if (!item->spec.originKind.isEmpty()) {
            const auto it = restorers_.constFind(item->spec.originKind);
            if (it != restorers_.cend() && it.value() && it.value()(*item))
                return;
        }
        showTaskDetails(taskId);
        return;
    }
    showTask(taskId);
}
}
