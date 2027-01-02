#pragma once

#include "quesail/debugger.hpp"
#include <QString>
#include <QVector>
#include <QWidget>
#include <functional>

class QLabel;
class QSlider;
class QStandardItem;
class QStandardItemModel;
class QToolButton;
class QTreeView;

namespace quesail::ui::debug_helpers {
QTreeView *makeDebugTable(QStandardItemModel *&model,
                          const QStringList &columns, QWidget *parent);
QStandardItem *makeCell(const QString &text);
void appendVariableRows(QStandardItem *parent, const quesail::DebugVariable &v,
                        int depth = 0);
void installDebugVariableContextMenu(
    QTreeView *view, std::function<void(const QString &)> onPrevChange,
    std::function<void(const QString &)> onNextChange,
    std::function<void(const QString &)> onSliceVariable = {});
} // namespace quesail::ui::debug_helpers

class DebugTimelineBar final : public QWidget {
    Q_OBJECT
  public:
    static constexpr int kMaxSteps = 500;
    static constexpr qint64 kMaxCachedBytes = 8 * 1024 * 1024;

    explicit DebugTimelineBar(QWidget *parent = nullptr);

    void clear();
    void setLiveSessionActive(bool active);
    void recordStep(quesail::DebugSnapshot snapshot);
    void loadTrace(const QVector<quesail::DebugSnapshot> &steps,
                   int initialIndex = 0);
    void jumpTo(int index);
    void stepBack();
    void stepForward();
    void jumpFirst();
    void jumpLatest();

    int findPreviousChange(const QString &variableName,
                           int fromIndex = -1) const;
    int findNextChange(const QString &variableName, int fromIndex = -1) const;

    int stepCount() const { return int(steps_.size()); }
    int currentIndex() const { return currentIndex_; }
    bool isReplaying() const;
    const quesail::DebugSnapshot *currentSnapshot() const;
    const QVector<quesail::DebugSnapshot> &steps() const { return steps_; }
    void applyTheme();

  signals:
    void stepSelected(int index, const quesail::DebugSnapshot &snapshot,
                      bool replayMode);

  private:
    static qint64 estimateBytes(const quesail::DebugSnapshot &snapshot);
    static void computeDiffs(const quesail::DebugSnapshot &prev,
                             quesail::DebugSnapshot &next);
    static const quesail::DebugVariable *
    findVariable(const quesail::DebugSnapshot &snapshot,
                 const QString &variableName);
    void syncUi();

    QVector<quesail::DebugSnapshot> steps_;
    qint64 cachedBytes_ = 0;
    int currentIndex_ = -1;
    bool liveSessionActive_ = false;
    bool updatingUi_ = false;
    QToolButton *firstButton_ = nullptr;
    QToolButton *prevButton_ = nullptr;
    QToolButton *nextButton_ = nullptr;
    QToolButton *latestButton_ = nullptr;
    QSlider *slider_ = nullptr;
    QLabel *statusLabel_ = nullptr;
};
