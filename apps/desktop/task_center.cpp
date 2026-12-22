#include "task_center.hpp"
#include "task_hover_popup.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QCursor>
#include <QDate>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStatusBar>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace quesail::ui {
namespace {
using Icon = QuickActionIcon;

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

QString stateText(TaskState state) {
    switch (state) {
    case TaskState::Queued: return "排队中";
    case TaskState::Running: return "进行中";
    case TaskState::Cancelling: return "正在取消";
    case TaskState::Succeeded: return "已完成";
    case TaskState::Failed: return "失败";
    case TaskState::Cancelled: return "已取消";
    }
    return {};
}
QString amount(qint64 value, TaskUnit unit) {
    if (unit == TaskUnit::Bytes) return QLocale().formattedDataSize(value);
    const auto count = QLocale().toString(value);
    switch (unit) {
    case TaskUnit::Rows: return quesail::trText(QStringLiteral("%1 行")).arg(count);
    case TaskUnit::Pages: return quesail::trText(QStringLiteral("%1 页")).arg(count);
    case TaskUnit::Items: return quesail::trText(QStringLiteral("%1 项")).arg(count);
    case TaskUnit::Bytes: break;
    }
    return count;
}
QString progressText(const TaskInfo& task) {
    const auto& progress = task.progress;
    if (progress.total > 0)
        return amount(progress.done, progress.unit) + " / " + amount(progress.total, progress.unit);
    if (progress.done > 0) return amount(progress.done, progress.unit);
    return task.active() ? progress.phase : QString{};
}
int percentage(const TaskInfo& info) {
    if (info.state == TaskState::Succeeded) return 100;
    if (info.progress.total <= 0) return 0;
    return int(std::clamp(100.0 * double(info.progress.done) / double(info.progress.total), 0.0, 100.0));
}
QStringList resolvedArtifacts(const TaskInfo& item) {
    if (!item.artifacts.isEmpty()) return item.artifacts;
    if (item.state == TaskState::Succeeded && !item.spec.output.isEmpty() &&
        QFileInfo::exists(item.spec.output))
        return {QFileInfo(item.spec.output).absoluteFilePath()};
    return {};
}
QString submittedTimeText(const QDateTime& dt) {
    if (!dt.isValid()) return {};
    if (dt.date() == QDate::currentDate()) return dt.time().toString(QStringLiteral("HH:mm:ss"));
    return dt.toString(QStringLiteral("MM-dd HH:mm"));
}
}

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
    for (auto* widget = dialog.parentWidget(); widget; widget = widget->parentWidget())
        if (auto* center = widget->findChild<TaskCenter*>("taskCenterController", Qt::FindDirectChildrenOnly)) {
            center->rememberDialog(id, dialog);
            return;
        }
}

class TaskListModel final : public QAbstractTableModel {
    QVector<TaskInfo> rows_;
public:
    explicit TaskListModel(QObject* parent) : QAbstractTableModel(parent) {}
    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : int(rows_.size()); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : 4; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
        const QString raw = QStringList{"任务", "状态", "进度", "提交时间"}.value(section);
        return raw.isEmpty() ? QVariant{} : quesail::trText(raw);
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid()) return {};
        const auto& task = rows_.at(index.row());
        if (role == Qt::DecorationRole && index.column() == 0) return quickActionIcon(Icon::Tasks, false);
        if (role == Qt::DecorationRole && index.column() == 1) return quickActionIcon(stateIcon(task.state), false);
        if (role == Qt::ToolTipRole && index.column() == 0 && !task.spec.scope.isEmpty())
            return "<qt>" + task.spec.scope.toHtmlEscaped() + "</qt>";
        if (role != Qt::DisplayRole) return {};
        switch (index.column()) {
        case 0: return task.spec.title;
        case 1: return stateText(task.state);
        case 2: return progressText(task);
        case 3: return submittedTimeText(task.submittedAt);
        }
        return {};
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
        emit dataChanged(index(row, 0), index(row, 3));
    }
};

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
    connect(&hoverOpenTimer_, &QTimer::timeout, this, [this] {
        if (entry_->isVisible() && !dialog_->isVisible() &&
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

    dialog_ = new Dialog(&window);
    dialog_->setObjectName("taskCenter");
    dialog_->setWindowTitle("后台任务");
    dialog_->setWindowModality(Qt::NonModal);
    dialog_->resize(1050, 600);
    dialog_->setMinimumSize(810, 470);
    bindThemeRefresh(dialog_, [this] {
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        dialog_->setPalette(buildThemePalette(spec));
        dialog_->setStyleSheet(
            QStringLiteral(R"(
                QDialog#taskCenter { background:%1; color:%2; }
                QLabel#taskCenterHeading { font-size:21px; font-weight:650; color:%2; }
                QLabel#taskCenterCount { color:%3; }
                QFrame#taskCenterDetails { background:%4; border:1px solid %5; border-radius:8px; }
                QLabel#taskCenterDetailTitle { color:%2; font-size:15px; font-weight:600; }
                QPlainTextEdit#backgroundTaskDetail { background:%4; border:0; color:%3; }
                QProgressBar#backgroundTaskProgress { border:1px solid %6; border-radius:6px; background:%7;
                    text-align:center; min-height:16px; color:%2; }
                QProgressBar#backgroundTaskProgress::chunk { background:%8; border-radius:5px; }
                QPushButton#restoreTaskWindow:enabled { color:%9; background:%10; border:1px solid %6; }
            )")
                .arg(c.bgCanvas, c.textPrimary, c.textSecondary, c.bgSurface, c.border,
                     c.accentBorder, c.bgSubtle, c.accent, c.accentText)
                .arg(c.accentSoft));
    });
    auto* layout = new QVBoxLayout(dialog_);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(13);
    auto* heading = new QHBoxLayout;
    auto* glyph = new QLabel(dialog_);
    glyph->setPixmap(quickActionIcon(Icon::Tasks, false).pixmap(22, 22));
    heading->addWidget(glyph);
    auto* title = new QLabel("后台任务", dialog_);
    title->setObjectName("taskCenterHeading");
    heading->addWidget(title);
    heading->addStretch();
    count_ = new QLabel(dialog_);
    count_->setObjectName("taskCenterCount");
    heading->addWidget(count_);
    layout->addLayout(heading);

    auto* splitter = new QSplitter(dialog_);
    splitter->setChildrenCollapsible(false);
    grid_ = new ObjectGrid(splitter);
    grid_->setObjectName("backgroundTaskList");
    model_ = new TaskListModel(grid_);
    grid_->setModel(model_);
    grid_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    grid_->setSelectionBehavior(QAbstractItemView::SelectRows);
    grid_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid_->setContextMenuPolicy(Qt::CustomContextMenu);
    grid_->verticalHeader()->hide();
    grid_->verticalHeader()->setDefaultSectionSize(34);
    grid_->setIconSize(QSize(15, 15));
    grid_->setAlternatingRowColors(true);
    grid_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    grid_->setColumnWidth(1, 96);
    grid_->setColumnWidth(2, 132);
    grid_->setColumnWidth(3, 104);
    splitter->addWidget(grid_);

    auto* panel = new QFrame(splitter);
    panel->setObjectName("taskCenterDetails");
    panel->setMinimumWidth(250);
    auto* side = new QVBoxLayout(panel);
    side->setContentsMargins(12, 11, 12, 12);
    side->setSpacing(8);
    detailTitle_ = new QLabel(panel);
    detailTitle_->setObjectName("taskCenterDetailTitle");
    detailTitle_->setTextFormat(Qt::PlainText);
    detailTitle_->setWordWrap(true);
    side->addWidget(detailTitle_);
    detail_ = new QPlainTextEdit(panel);
    detail_->setObjectName("backgroundTaskDetail");
    detail_->setReadOnly(true);
    detail_->setFrameShape(QFrame::NoFrame);
    side->addWidget(detail_, 1);
    progress_ = new QProgressBar(panel);
    progress_->setObjectName("backgroundTaskProgress");
    side->addWidget(progress_);
    artifacts_ = new Select(panel);
    artifacts_->setObjectName("backgroundTaskFiles");
    artifacts_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    side->addWidget(artifacts_);
    splitter->addWidget(panel);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({665, 325});
    layout->addWidget(splitter, 1);

    auto* actions = new QHBoxLayout;
    reopen_ = new PushButton("恢复任务窗口", dialog_);
    reopen_->setObjectName("restoreTaskWindow");
    stop_ = new PushButton("取消任务", dialog_);
    stop_->setObjectName("cancelBackgroundTask");
    openFile_ = new PushButton("打开文件", dialog_);
    openFile_->setObjectName("openTaskFile");
    openFolder_ = new PushButton("打开所在文件夹", dialog_);
    openFolder_->setObjectName("openTaskFolder");
    delete_ = new PushButton("删除任务", dialog_);
    delete_->setObjectName("deleteBackgroundTask");
    clear_ = new PushButton("清除已结束任务", dialog_);
    clear_->setObjectName("clearFinishedTasks");
    reopen_->setIcon(quickActionIcon(Icon::Unfold, false));
    stop_->setIcon(quickActionIcon(Icon::Stop, false));
    openFile_->setIcon(quickActionIcon(Icon::Document, false));
    openFolder_->setIcon(quickActionIcon(Icon::Open, false));
    delete_->setIcon(quickActionIcon(Icon::Remove, false));
    clear_->setIcon(quickActionIcon(Icon::Erase, false));
    for (auto* button : {reopen_, stop_, openFile_, openFolder_}) actions->addWidget(button);
    actions->addStretch();
    actions->addWidget(delete_);
    actions->addWidget(clear_);
    layout->addLayout(actions);

    connect(entry_, &QPushButton::clicked, this, [this] {
        hoverOpenTimer_.stop();
        hoverCloseTimer_.stop();
        hoverPopup_->hide();
        show();
    });
    connect(grid_->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this] { refreshSelection(); });
    connect(grid_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { refreshSelection(); });
    connect(grid_, &QTableView::doubleClicked, this, [this] {
        if (reopen_->isEnabled()) reopen();
        else if (openFile_->isEnabled()) openArtifact(false);
    });
    connect(grid_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        const auto idx = grid_->indexAt(pos);
        if (idx.isValid() && !grid_->selectionModel()->isSelected(idx))
            grid_->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        if (selectedIds().isEmpty()) return;
        ContextMenu menu(dialog_);
        menu.setObjectName(QStringLiteral("taskCenterContextMenu"));
        auto* actReopen = addIconAction(menu, Icon::Unfold, QStringLiteral("恢复任务窗口"), this, [this] { reopen(); });
        actReopen->setEnabled(reopen_->isEnabled());
        auto* actStop = addIconAction(menu, Icon::Stop, QStringLiteral("取消任务"), this, [this] { tasks_.cancel(selectedId()); });
        actStop->setEnabled(stop_->isEnabled());
        menu.addSeparator();
        auto* actFile = addIconAction(menu, Icon::Document, QStringLiteral("打开文件"), this, [this] { openArtifact(false); });
        actFile->setEnabled(openFile_->isEnabled());
        auto* actFolder = addIconAction(menu, Icon::Open, QStringLiteral("打开所在文件夹"), this, [this] { openArtifact(true); });
        actFolder->setEnabled(openFolder_->isEnabled());
        menu.addSeparator();
        auto* actDelete = addIconAction(menu, Icon::Remove, QStringLiteral("删除任务"), this, [this] { deleteSelected(); });
        actDelete->setEnabled(delete_->isEnabled());
        menu.execAt(grid_->viewport()->mapToGlobal(pos), dialog_);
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
    connect(&tasks_, &BackgroundTasks::changed, this, [this](const QString& id) { refresh(id); });
    dialog_->installEventFilter(this);
    refresh({});
}

bool TaskCenter::eventFilter(QObject* watched, QEvent* event) {
    if (!event) return QObject::eventFilter(watched, event);
    if (watched == dialog_ && event->type() == QEvent::LanguageChange) {
        retranslate();
    } else if (watched == entry_) {
        if (event->type() == QEvent::Enter) {
            hoverCloseTimer_.stop();
            if (!dialog_->isVisible()) hoverOpenTimer_.start();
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
        }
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
}

void TaskCenter::show() {
    showTask({});
}

void TaskCenter::showTask(const QString& selectTaskId) {
    hoverOpenTimer_.stop();
    hoverCloseTimer_.stop();
    if (hoverPopup_) hoverPopup_->hide();
    refresh({});
    if (!selectTaskId.isEmpty()) {
        const int row = model_->indexOf(selectTaskId);
        if (row >= 0) grid_->selectionModel()->setCurrentIndex(model_->index(row, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
    dialog_->show();
    dialog_->raise();
    dialog_->activateWindow();
}

void TaskCenter::rememberDialog(const QString& id, QDialog& details, bool keepFinished) {
    dialogs_.insert(id, {&details, keepFinished});
    refreshSelection();
}

QString TaskCenter::selectedId() const { return model_->idAt(grid_->currentIndex().row()); }

QStringList TaskCenter::selectedIds() const {
    QStringList ids;
    if (!grid_->selectionModel()) return ids;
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

    const auto selected = selectedId();
    const auto* task = tasks_.info(id);
    const int row = model_->indexOf(id);
    if (task && row >= 0) {
        model_->update(row, *task);
        if (!task->active() && !dialogs_.value(id).keepFinished) dialogs_.remove(id);
        count_->setText(quesail::trText(QString("%1 项进行中 / %2 项任务")).arg(active).arg(model_->rowCount()));
        if (id == selected) refreshSelection();
        clear_->setEnabled(model_->rowCount() > active);
        if (hoverPopup_ && hoverPopup_->isVisible()) hoverPopup_->refresh();
        return;
    }

    const QSignalBlocker hold(grid_->selectionModel());
    model_->replace(tasks_.history());
    for (auto it = dialogs_.begin(); it != dialogs_.end();) {
        if (it->dialog && tasks_.info(it.key())) { ++it; continue; }
        if (it->dialog && it->keepFinished) it->dialog->deleteLater();
        it = dialogs_.erase(it);
    }
    const int selectedRow = model_->indexOf(selected);
    if (model_->rowCount()) grid_->selectionModel()->setCurrentIndex(model_->index(std::max(0, selectedRow), 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    clear_->setEnabled(model_->rowCount() > active);
    count_->setText(quesail::trText(QString("%1 项进行中 / %2 项任务")).arg(active).arg(model_->rowCount()));
    refreshSelection();
    if (hoverPopup_ && hoverPopup_->isVisible()) hoverPopup_->refresh();
}

void TaskCenter::refreshSelection() {
    const auto id = selectedId();
    const auto* item = tasks_.info(id);
    const bool running = item && item->active();
    const auto path = artifacts_->currentData().toString();
    artifacts_->clear();
    if (item)
        for (const auto& artifact : resolvedArtifacts(*item))
            artifacts_->addItem(QDir::toNativeSeparators(artifact), artifact);
    auto previous = artifacts_->findData(path);
    if (previous >= 0) artifacts_->setCurrentIndex(previous);
    artifacts_->setVisible(artifacts_->count() > 0);
    openFile_->setEnabled(artifacts_->count() > 0);
    openFolder_->setEnabled(artifacts_->count() > 0);
    delete_->setEnabled(!deletableSelectedIds().isEmpty());
    stop_->setEnabled(running && item->state != TaskState::Cancelling);
    const auto window = dialogs_.value(id);
    reopen_->setEnabled(window.dialog && (running || window.keepFinished));

    progress_->setVisible(item != nullptr);
    if (!item) {
        detailTitle_->setText("暂无后台任务");
        detail_->clear();
        return;
    }
    detailTitle_->setText(item->spec.title);
    const bool indeterminate = item->state == TaskState::Running && !item->progress.total;
    progress_->setRange(0, indeterminate ? 0 : 100);
    if (!indeterminate) progress_->setValue(percentage(*item));
    progress_->setFormat(item->state == TaskState::Running ? QString("%p%") : stateText(item->state));
    QStringList lines;
    if (!item->spec.scope.isEmpty()) lines << item->spec.scope;
    if (item->active() && !item->progress.phase.isEmpty()) lines << item->progress.phase;
    if (!item->detail.isEmpty()) lines << item->detail.left(2048);
    if (!item->error.isEmpty()) lines << item->error.left(4096);
    const auto details = lines.join('\n');
    if (details != detail_->toPlainText()) detail_->setPlainText(details);
}

void TaskCenter::openArtifact(bool directory) {
    openArtifactPath(artifacts_->currentData().toString(), directory);
}

void TaskCenter::openArtifactPath(const QString& path, bool directory) {
    if (path.isEmpty()) return;
    const QFileInfo info(path);
    const QString target = directory && !info.isDir() ? info.absolutePath() : info.absoluteFilePath();
    if (!QFileInfo::exists(target) || !QDesktopServices::openUrl(QUrl::fromLocalFile(target)))
        detail_->setPlainText(quesail::trText(QStringLiteral("无法打开结果位置：%1")).arg(QDir::toNativeSeparators(target)));
}

void TaskCenter::reopen() {
    if (const auto window = dialogs_.value(selectedId()).dialog) {
        window->showNormal();
        window->raise();
        window->activateWindow();
    }
}
}
