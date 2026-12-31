#pragma once

#include "components.hpp"
#include "dependency_graph_view.hpp"
#include "quesail/object_management.hpp"
#include <functional>

class QLabel;
class QStandardItemModel;
class QTreeWidget;
class SqlReadOnlyView;
namespace quesail::ui {
class ObjectGrid;
class ObjectDetailsDialog final : public Dialog {
public:
    ObjectDetailsDialog(const ConnectionProfile &, const CatalogNode &, QWidget *parent,
                        const QString &initialSection = {});
    void showDetails(const CatalogObjectDetails &);
    void showDependencies(const CatalogDependencyResult &);
    void showSection(const QString &section);
    QString pendingDependencyRequest() const { return pendingDependencyRequest_; }
    bool dependencyRequestPending() const { return !pendingDependencyRequest_.isEmpty(); }
    // MainWindow submits these requests on the worker thread. Both return
    // false when the service is busy.
    std::function<bool(bool completeGraph, const QString &requestId)> requestDependencies;
    std::function<void(const CatalogDependencyObject &)> openDependency;

private:
    bool namespaceDetails_;
    QString objectName_;
    QStandardItemModel *properties_;
    ObjectGrid *propertiesGrid_ = nullptr;
    SqlReadOnlyView *sql_;
    QLabel *status_;
    QTabWidget *sections_ = nullptr;
    QWidget *propertiesPage_ = nullptr, *definitionPage_ = nullptr;
    QWidget *dependenciesPage_ = nullptr, *dependentsPage_ = nullptr, *graphPage_ = nullptr;
    QTreeWidget *dependenciesList_ = nullptr, *dependentsList_ = nullptr;
    QLabel *dependenciesStatus_ = nullptr, *dependentsStatus_ = nullptr, *graphStatus_ = nullptr;
    DependencyGraphView *graph_ = nullptr;
    Button *dependenciesRefresh_ = nullptr, *dependentsRefresh_ = nullptr;
    Button *dependenciesFullGraph_ = nullptr, *dependentsFullGraph_ = nullptr;
    Button *graphLocal_ = nullptr, *graphFull_ = nullptr, *graphFit_ = nullptr;
    Button *graphZoomOut_ = nullptr, *graphZoomReset_ = nullptr, *graphZoomIn_ = nullptr;
    CatalogDependencyObject focus_;
    QVector<CatalogDependencyEdge> localEdges_, fullEdges_;
    QString initialSection_, pendingDependencyRequest_;
    bool detailsLoaded_ = false, localLoaded_ = false, fullLoaded_ = false;
    bool graphLocalShown_ = true;
    bool pendingCompleteGraph_ = false;
    void buildDependencyTabs();
    void ensureDependencyTab();
    void startDependencyRequest(bool completeGraph);
    void setDependencyBusy(bool busy, bool completeGraph);
    void fillDependencyList(QTreeWidget *, const QVector<CatalogDependencyEdge> &, bool dependents);
    void showLocalGraph();
    void showFullGraph();
    void openSelectedDependency(QTreeWidget *);
    QString dependencyNotice(const CatalogDependencyResult &) const;
};
using ObjectDropFinished = std::function<void(const CatalogObjectChangeResult &)>;
using ObjectDropSubmit = std::function<bool(bool cascade, ObjectDropFinished)>;
using ObjectDropSqlBuilder = std::function<QString(bool cascade)>;
bool confirmObjectDrop(QWidget *parent, const ConnectionProfile &, const CatalogNode &, CatalogObjectChange,
                       const QString &sql, ObjectDropSubmit submit, ObjectDropSqlBuilder sqlBuilder = {},
                       bool requireNameConfirm = true, bool canCheckDependencies = false);
bool confirmObjectDrop(QWidget *parent, const ConnectionProfile &, const CatalogNode &, CatalogObjectChange,
                       const QString &sql, std::function<bool(ObjectDropFinished)> submit = {},
                       bool requireNameConfirm = true, bool canCheckDependencies = false);
std::optional<QString> chooseObjectName(QWidget *parent, const ConnectionProfile &, const CatalogNode &);
bool confirmObjectBatchDrop(QWidget *parent, DatabaseKind, int count, bool cascade, const QStringList &sql,
                            bool requireNameConfirm = true,
                            const std::optional<ConnectionProfile> &impactProfile = {},
                            const QVector<CatalogNode> &impactNodes = {});
} // namespace quesail::ui
