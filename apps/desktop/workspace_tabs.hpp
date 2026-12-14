#pragma once

#include "quesail/types.hpp"
#include "workspace_tab_settings.hpp"
#include <QColor>
#include <QList>
#include <QPointer>
#include <QTabWidget>
#include <functional>

class QFrame;
class QLineEdit;
class QResizeEvent;
class QTabBar;
class QToolButton;
class QTreeWidget;
class QWheelEvent;

namespace quesail::ui {

bool handleTabBarWheelEvent(QTabBar* bar, QWheelEvent* event);
QColor tabAccentColorForEnvironment(quesail::ConnectionEnvironment env, bool darkTheme = false);

class WorkspaceTabs final : public QTabWidget {
    Q_OBJECT
public:
    explicit WorkspaceTabs(QWidget* parent = nullptr);
    void applyPreferences(const WorkspaceTabSettings& settings);
    void setConnectionNameResolver(std::function<QString(const QWidget*)> resolver);
    static QString formatTabTitleWithConnectionPrefix(const QString& title, const QString& connectionName, bool enabled);
    static QString formatConnectionPrefixLabel(const QString& connectionName, const QString& userName, bool includeUser);
    int insertWorkspace(QWidget* pane, const QIcon& icon, const QString& title);
    void setCurrentIndex(int index);
    void setCurrentWidget(QWidget* pane);
    void setTabText(int index, const QString& title);
    QString tabText(int index) const;
    bool isPinned(int index) const;
    void setPinned(int index, bool pinned);
    void setRestoring(bool restoring);
    void restoreTabState(int index, bool pinned, qulonglong lastUsed);
    qulonglong lastUsed(int index) const;
    void showTabPicker(bool allTabs = true);
    void setTabFilterText(const QString& text);
    QString tabFilterText() const;
    static bool matchesTabFilter(const QString& tabTitle, const QString& filterText);
    void setTabAccentColor(int index, const QColor& color);
    QColor tabAccentColor(int index) const;

signals:
    void newQueryRequested();

protected:
    void resizeEvent(QResizeEvent*) override;
    void tabInserted(int index) override;
    void tabRemoved(int index) override;

private:
    void addCloseButton(int index);
    void scheduleLayout();
    void fitTabs();
    void rebuildPicker();
    void choosePickerRow(bool close);
    int pinnedCount() const;
    QString effectiveTabTitle(const QWidget* pane, const QString& baseTitle) const;
    void refreshAllTabTitles();

    WorkspaceTabSettings settings_;
    std::function<QString(const QWidget*)> connectionNameResolver_;
    QWidget* leftTools_;
    QWidget* rightTools_;
    QToolButton* newQuery_;
    QToolButton* overflow_;
    QToolButton* tabFilterButton_ = nullptr;
    QLineEdit* tabFilterInput_ = nullptr;
    QString tabFilterText_;
    QPointer<QFrame> picker_;
    QLineEdit* search_ = nullptr;
    QTreeWidget* choices_ = nullptr;
    QList<QPointer<QWidget>> pickerPanes_;
    qulonglong clock_ = 0;
    bool layoutPending_ = false;
    bool restoring_ = false;
    bool pickerAllTabs_ = true;
};

bool canCloseWorkspaceTabAt(int index, int totalTabs, bool allowClosingLastTab = true);

} // namespace quesail::ui
