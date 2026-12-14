#pragma once

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "object_design_pane.hpp"
#include "quesail/cql_views.hpp"
#include <QSet>
#include <QStandardItemModel>

class SqlReadOnlyView;
namespace quesail { class QueryService; }

class CqlViewPane final : public ObjectDesignPane {
    Q_OBJECT
public:
    CqlViewPane(quesail::ConnectionProfile profile,
                quesail::CatalogNode node,
                bool edit,
                quesail::QueryService &service,
                ObjectProfileProvider authenticate = {},
                QWidget *parent = nullptr);
    bool matchesTarget(const QString &id, const quesail::CatalogNode &node) const;
    void focusInput();
    void requestLoad();
    void cancelOrClose();
    void setBusy(bool) override;

    QString tabTitle() const override;
    bool hasDraftChanges() const override;
    bool isOperationInProgress() const override { return loading_ || saving_; }
    bool canExecute() const override;
    void requestExecute() override;
    QString closeConfirmTitle() const override { return "关闭物化视图设计"; }
    QString closeConfirmMessage(const QString &title) const override {
        return quesail::trText(QString("放弃“%1”尚未保存的物化视图修改并关闭？")).arg(title);
    }
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

signals:
    void activityChanged();
    void applied(const quesail::CatalogNode &);

private:
    quesail::ConnectionProfile profile_;
    quesail::CatalogNode node_;
    bool edit_ = false;
    quesail::QueryService &service_;
    ObjectProfileProvider authenticate_;
    quesail::CqlViewRequest request_;
    QStringList keys_;
    QSet<QString> required_;
    QVector<quesail::CatalogNode> availableTables_;
    QString requestId_, catalogId_, catalogKind_, saveId_, lastTitle_;
    bool loading_ = false, saving_ = false, serviceBusy_ = false, saved_ = false, updatingProjection_ = false;

    QWidget *formContainer_ = nullptr;
    quesail::ui::MultiLineInput *comment_ = nullptr;
    quesail::ui::NumberInput *grace_ = nullptr;
    quesail::ui::TextInput *name_ = nullptr;
    quesail::ui::Select *source_ = nullptr;
    quesail::ui::ObjectList *keyList_ = nullptr;
    quesail::ui::Select *extraKey_ = nullptr;
    quesail::ui::NumberInput *partitionCount_ = nullptr;
    quesail::ui::PushButton *addKey_ = nullptr, *removeKey_ = nullptr, *up_ = nullptr, *down_ = nullptr;
    quesail::ui::PushButton *reload_ = nullptr, *close_ = nullptr, *save_ = nullptr;
    QStandardItemModel projection_, keyModel_;
    SqlReadOnlyView *preview_ = nullptr;
    QLabel *notice_ = nullptr;

    void requestCatalog(quesail::CatalogNode parent, const QString &kind);
    void applyColumns(const QVector<quesail::CatalogNode> &columns);
    void renderKeys(int selected = 0);
    void selectionChanged();
    void moveKey(int offset);
    void rebuild();
    void updateTitle();
};
