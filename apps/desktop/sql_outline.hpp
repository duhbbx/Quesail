#pragma once

#include <QMetaObject>
#include <QSplitter>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <memory>

class QLabel;
class QShowEvent;
class QHideEvent;
class QToolButton;
class QTreeWidgetItem;
class SqlEditor;
namespace quesail::ui { class ObjectTree; }
namespace quesail::sql::compiler { struct SqlOutline; }

class SqlEditorArea final : public QSplitter {
    Q_OBJECT
public:
    SqlEditorArea(SqlEditor *editor, QToolButton *outlineToggle, bool open,
                  QWidget *parent = nullptr);
    ~SqlEditorArea() override;
    bool outlineOpen() const;
    void setOutlineOpen(bool open);
    void setBreadcrumbsEnabled(bool enabled);
    bool breadcrumbsEnabled() const { return breadcrumbsEnabled_; }
    QStringList breadcrumbLabels() const;
    void refreshBreadcrumbsNow();

protected:
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void observeDocument();
    void refresh();
    void scheduleBreadcrumbs();
    void launch();
    void showOutline(const quesail::sql::compiler::SqlOutline &result, const QVector<int> &offsets);
    void nodeMenu(const QPoint &position);
    void locate(QTreeWidgetItem *, bool select);
    void scheduleOutlineCursorSync();
    void syncOutlineSelectionToCursor();
    void previewOutlineItem(QTreeWidgetItem *item);
    void copy(QTreeWidgetItem *);
    void updateOutlineHeaderActions();
    QString unavailableReason() const;
    bool current() const;

    SqlEditor *editor_;
    QToolButton *toggle_;
    QWidget *outline_;
    QWidget *editorContainer_ = nullptr;
    QWidget *breadcrumbsBar_ = nullptr;
    QToolButton *expandAllBtn_ = nullptr;
    QToolButton *collapseAllBtn_ = nullptr;
    quesail::ui::ObjectTree *tree_;
    QLabel *status_;
    QTimer debounce_;
    QTimer breadcrumbDebounce_;
    QTimer cursorSyncDebounce_;
    bool syncingFromOutline_ = false;
    QStringList breadcrumbLabels_;
    QMetaObject::Connection documentChanged_;
    QMetaObject::Connection cursorChanged_;
    std::shared_ptr<std::atomic_bool> cancel_;
    quint64 generation_ = 0, shownGeneration_ = 0;
    bool running_ = false;
    bool breadcrumbsEnabled_ = false;
    bool outlineOpen_ = false;
    int lastOutlineWidth_ = 220;
};
