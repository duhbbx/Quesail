#include "debug_timeline_bar.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QSlider>
#include <QStandardItemModel>
#include <QTreeView>

namespace quesail::ui::debug_helpers {

QTreeView *makeDebugTable(QStandardItemModel *&model,
                          const QStringList &columns, QWidget *parent) {
    auto *view = new QTreeView(parent);
    view->setAlternatingRowColors(true);
    view->setUniformRowHeights(true);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    model = new QStandardItemModel(view);
    model->setHorizontalHeaderLabels(columns);
    view->setModel(model);
    view->header()->setStretchLastSection(true);
    view->header()->setDefaultSectionSize(180);
    return view;
}

QStandardItem *makeCell(const QString &text) {
    auto *item = new QStandardItem(text.left(32768));
    item->setEditable(false);
    item->setToolTip(text.left(32768));
    return item;
}

void appendVariableRows(QStandardItem *parent, const quesail::DebugVariable &v,
                        int depth) {
    if (depth > 8)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    auto *name = makeCell(v.name);
    auto *type = makeCell(v.type);
    const QString text = v.stale
        ? quesail::trText(QStringLiteral("执行后未更新：%1")).arg(v.value)
        : !v.error.isEmpty()
            ? quesail::trText(QStringLiteral("不可用：%1")).arg(v.error)
            : v.value;
    auto *value = makeCell(text);
    if (v.changed) {
        const QColor changedBg(c.badgeStagingBg);
        const QColor changedFg(c.badgeStagingFg);
        for (auto *item : {name, type, value}) {
            item->setBackground(changedBg);
            item->setForeground(changedFg);
        }
    }
    if (v.stale || !v.error.isEmpty())
        value->setForeground(QColor(c.danger));
    parent->appendRow({name, type, value});
    for (const auto &child : v.children)
        appendVariableRows(name, child, depth + 1);
}

void installDebugVariableContextMenu(
    QTreeView *view, std::function<void(const QString &)> onPrevChange,
    std::function<void(const QString &)> onNextChange,
    std::function<void(const QString &)> onSliceVariable) {
    if (!view)
        return;
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(
        view, &QWidget::customContextMenuRequested, view,
        [view, onPrevChange = std::move(onPrevChange),
         onNextChange = std::move(onNextChange),
         onSliceVariable = std::move(onSliceVariable)](const QPoint &point) {
            const auto idx = view->indexAt(point);
            if (!idx.isValid())
                return;
            const QString varName = idx.sibling(idx.row(), 0).data().toString();
            const QString rawVal = idx.sibling(idx.row(), 2).data().toString();
            quesail::ui::ContextMenu menu(view);
            if (!varName.isEmpty() && onPrevChange) {
                quesail::ui::addIconAction(
                    menu, QuickActionIcon::Previous,
                    QStringLiteral("跳到上次变化"), view,
                    [onPrevChange, varName] { onPrevChange(varName); });
            }
            if (!varName.isEmpty() && onNextChange) {
                quesail::ui::addIconAction(
                    menu, QuickActionIcon::Next,
                    QStringLiteral("跳到下次变化"), view,
                    [onNextChange, varName] { onNextChange(varName); });
            }
            if (!varName.isEmpty() && onSliceVariable) {
                quesail::ui::addIconAction(
                    menu, QuickActionIcon::Filter,
                    QStringLiteral("动态变量切片"), view,
                    [onSliceVariable, varName] { onSliceVariable(varName); });
            }
            quesail::ui::addIconAction(
                menu, QuickActionIcon::Copy, QStringLiteral("复制值"), view,
                [rawVal] { QApplication::clipboard()->setText(rawVal); });
            menu.execAt(view->viewport()->mapToGlobal(point), view);
        });
}

} // namespace quesail::ui::debug_helpers

DebugTimelineBar::DebugTimelineBar(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("debugTimelineBar"));
    setAutoFillBackground(true);

    using Icon = quesail::ui::QuickActionIcon;
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(8, 3, 8, 3);
    layout->setSpacing(6);

    firstButton_ = new quesail::ui::Button(
        QStringLiteral("首步"), QStringLiteral("debugTimelineFirst"), Icon::First);
    prevButton_ = new quesail::ui::Button(
        QStringLiteral("上一步"), QStringLiteral("debugTimelinePrev"), Icon::Previous);
    nextButton_ = new quesail::ui::Button(
        QStringLiteral("下一步"), QStringLiteral("debugTimelineNext"), Icon::Next);
    latestButton_ = new quesail::ui::Button(
        QStringLiteral("最新"), QStringLiteral("debugTimelineLatest"), Icon::Locate);

    firstButton_->setToolTip(QStringLiteral("跳到记录的第一步"));
    prevButton_->setToolTip(QStringLiteral("回看上一步快照"));
    nextButton_->setToolTip(QStringLiteral("前进到下一步快照"));
    latestButton_->setToolTip(QStringLiteral("跳回最新一步"));

    slider_ = new QSlider(Qt::Horizontal, this);
    slider_->setObjectName(QStringLiteral("debugTimelineSlider"));
    slider_->setMinimum(0);
    slider_->setMaximum(0);
    slider_->setSingleStep(1);
    slider_->setPageStep(5);
    slider_->setMinimumWidth(140);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("debugTimelineStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);

    layout->addWidget(firstButton_);
    layout->addWidget(prevButton_);
    layout->addWidget(slider_, 1);
    layout->addWidget(nextButton_);
    layout->addWidget(latestButton_);
    layout->addWidget(statusLabel_);

    connect(firstButton_, &QToolButton::clicked, this,
            &DebugTimelineBar::jumpFirst);
    connect(prevButton_, &QToolButton::clicked, this,
            &DebugTimelineBar::stepBack);
    connect(nextButton_, &QToolButton::clicked, this,
            &DebugTimelineBar::stepForward);
    connect(latestButton_, &QToolButton::clicked, this,
            &DebugTimelineBar::jumpLatest);
    connect(slider_, &QSlider::valueChanged, this, [this](int value) {
        if (!updatingUi_)
            jumpTo(value);
    });

    applyTheme();
    syncUi();
    hide();
}

void DebugTimelineBar::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    QPalette pal = palette();
    pal.setColor(QPalette::Window, QColor(c.bgSubtle));
    setPalette(pal);

    QPalette labelPal = statusLabel_->palette();
    labelPal.setColor(QPalette::WindowText,
                      QColor(isReplaying() ? c.accent : c.textSecondary));
    statusLabel_->setPalette(labelPal);
}

qint64 DebugTimelineBar::estimateBytes(const quesail::DebugSnapshot &snapshot) {
    qint64 bytes = 128 + snapshot.source.size() * 2 +
                   snapshot.routine.size() * 2 + snapshot.schema.size() * 2;
    for (const auto &v : snapshot.variables)
        bytes += 64 + v.name.size() * 2 + v.type.size() * 2 +
                 v.value.size() * 2 + v.error.size() * 2;
    for (const auto &w : snapshot.watches)
        bytes += 64 + w.name.size() * 2 + w.value.size() * 2;
    for (const auto &f : snapshot.frames)
        bytes += 64 + f.routine.size() * 2 + f.arguments.size() * 2;
    return bytes;
}

const quesail::DebugVariable *
DebugTimelineBar::findVariable(const quesail::DebugSnapshot &snapshot,
                               const QString &variableName) {
    const QString key = variableName.toCaseFolded();
    for (const auto &v : snapshot.variables) {
        if (v.name.toCaseFolded() == key)
            return &v;
    }
    return nullptr;
}

void DebugTimelineBar::computeDiffs(const quesail::DebugSnapshot &prev,
                                    quesail::DebugSnapshot &next) {
    for (auto &v : next.variables) {
        const auto *before = findVariable(prev, v.name);
        if (!before) {
            v.changed = false;
            continue;
        }
        v.changed = (before->isNull != v.isNull) || (before->value != v.value) ||
                    (before->error != v.error);
    }
}

void DebugTimelineBar::clear() {
    steps_.clear();
    cachedBytes_ = 0;
    currentIndex_ = -1;
    liveSessionActive_ = false;
    syncUi();
    hide();
}

void DebugTimelineBar::setLiveSessionActive(bool active) {
    liveSessionActive_ = active;
    syncUi();
}

void DebugTimelineBar::recordStep(quesail::DebugSnapshot snapshot) {
    snapshot.traceSteps.clear();
    // Avoid duplicating source text across hundreds of interactive steps.
    if (!steps_.isEmpty() && !snapshot.source.isEmpty() &&
        snapshot.source == steps_.last().source) {
        snapshot.source = steps_.last().source;
    }
    if (!steps_.isEmpty())
        computeDiffs(steps_.last(), snapshot);
    const qint64 stepBytes = estimateBytes(snapshot);
    steps_.push_back(std::move(snapshot));
    cachedBytes_ += stepBytes;
    while (int(steps_.size()) > kMaxSteps ||
           (int(steps_.size()) > 1 && cachedBytes_ > kMaxCachedBytes)) {
        cachedBytes_ -= estimateBytes(steps_.first());
        steps_.removeFirst();
    }
    currentIndex_ = int(steps_.size()) - 1;
    syncUi();
    if (!isVisible())
        show();
}

void DebugTimelineBar::loadTrace(const QVector<quesail::DebugSnapshot> &steps,
                                 int initialIndex) {
    steps_.clear();
    cachedBytes_ = 0;
    currentIndex_ = -1;
    const int count = qMin(int(steps.size()), kMaxSteps);
    for (int i = 0; i < count; ++i) {
        auto copy = steps.at(i);
        copy.traceSteps.clear();
        if (!steps_.isEmpty() && !copy.source.isEmpty() &&
            copy.source == steps_.last().source) {
            copy.source = steps_.last().source;
        }
        const qint64 bytes = estimateBytes(copy);
        if (!steps_.isEmpty() && cachedBytes_ + bytes > kMaxCachedBytes)
            break;
        steps_.push_back(std::move(copy));
        cachedBytes_ += bytes;
    }
    if (steps_.isEmpty()) {
        syncUi();
        hide();
        return;
    }
    currentIndex_ = qBound(0, initialIndex, int(steps_.size()) - 1);
    syncUi();
    show();
}

bool DebugTimelineBar::isReplaying() const {
    if (currentIndex_ < 0 || steps_.isEmpty())
        return false;
    return !liveSessionActive_ || currentIndex_ < int(steps_.size()) - 1;
}

const quesail::DebugSnapshot *DebugTimelineBar::currentSnapshot() const {
    if (currentIndex_ < 0 || currentIndex_ >= int(steps_.size()))
        return nullptr;
    return &steps_.at(currentIndex_);
}

void DebugTimelineBar::jumpTo(int index) {
    if (steps_.isEmpty())
        return;
    const int clamped = qBound(0, index, int(steps_.size()) - 1);
    if (clamped == currentIndex_) {
        syncUi();
        return;
    }
    currentIndex_ = clamped;
    syncUi();
    emit stepSelected(currentIndex_, steps_.at(currentIndex_), isReplaying());
}

void DebugTimelineBar::stepBack() { jumpTo(currentIndex_ - 1); }

void DebugTimelineBar::stepForward() { jumpTo(currentIndex_ + 1); }

void DebugTimelineBar::jumpFirst() { jumpTo(0); }

void DebugTimelineBar::jumpLatest() { jumpTo(int(steps_.size()) - 1); }

int DebugTimelineBar::findPreviousChange(const QString &variableName,
                                         int fromIndex) const {
    if (steps_.isEmpty() || variableName.isEmpty())
        return -1;
    const int start = (fromIndex < 0 ? currentIndex_ : fromIndex) - 1;
    for (int i = qMin(start, int(steps_.size()) - 1); i >= 0; --i) {
        const auto *cur = findVariable(steps_.at(i), variableName);
        if (!cur)
            continue;
        if (cur->changed)
            return i;
        if (i == 0)
            continue;
        const auto *prev = findVariable(steps_.at(i - 1), variableName);
        if (!prev || prev->isNull != cur->isNull || prev->value != cur->value ||
            prev->error != cur->error) {
            return i;
        }
    }
    return -1;
}

int DebugTimelineBar::findNextChange(const QString &variableName,
                                     int fromIndex) const {
    if (steps_.isEmpty() || variableName.isEmpty())
        return -1;
    const int start = (fromIndex < 0 ? currentIndex_ : fromIndex) + 1;
    for (int i = qMax(0, start); i < int(steps_.size()); ++i) {
        const auto *cur = findVariable(steps_.at(i), variableName);
        if (!cur)
            continue;
        if (cur->changed)
            return i;
        if (i == 0)
            continue;
        const auto *prev = findVariable(steps_.at(i - 1), variableName);
        if (!prev || prev->isNull != cur->isNull || prev->value != cur->value ||
            prev->error != cur->error) {
            return i;
        }
    }
    return -1;
}

void DebugTimelineBar::syncUi() {
    updatingUi_ = true;
    const int total = int(steps_.size());
    const bool hasSteps = total > 0 && currentIndex_ >= 0;
    slider_->setEnabled(total > 1);
    slider_->setMaximum(qMax(0, total - 1));
    slider_->setValue(hasSteps ? currentIndex_ : 0);
    firstButton_->setEnabled(hasSteps && currentIndex_ > 0);
    prevButton_->setEnabled(hasSteps && currentIndex_ > 0);
    nextButton_->setEnabled(hasSteps && currentIndex_ < total - 1);
    latestButton_->setEnabled(hasSteps && currentIndex_ < total - 1);
    if (!hasSteps) {
        statusLabel_->clear();
    } else {
        const int lineNo = steps_.at(currentIndex_).line;
        QString label =
            quesail::trText(QStringLiteral("时间轴 · 第 %1 / %2 步 · 行 %3"))
                .arg(currentIndex_ + 1)
                .arg(total)
                .arg(lineNo);
        if (isReplaying())
            label += quesail::trText(QStringLiteral(" · 回放中"));
        statusLabel_->setText(label);
    }
    applyTheme();
    updatingUi_ = false;
}
