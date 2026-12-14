#pragma once

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "object_design_pane.hpp"
#include "quesail/sqlserver_indexed_views.hpp"

class QStandardItemModel;
class SqlEditor;
class SqlReadOnlyView;
namespace quesail { class QueryService; }

class SqlServerIndexedViewPane final : public ObjectDesignPane {
    Q_OBJECT
public:
    SqlServerIndexedViewPane(quesail::ConnectionProfile profile,
                             quesail::CatalogNode scope,
                             bool existing,
                             quesail::QueryService &service,
                             ObjectProfileProvider authenticate = {},
                             QWidget *parent = nullptr);
    bool matchesTarget(const QString &id, const quesail::CatalogNode &scope) const;
    void focusInput();
    void requestInspect();
    void cancelOrClose();
    void setBusy(bool) override;
    MetadataEditor metadataEditor() const override;

    QString tabTitle() const override;
    bool hasDraftChanges() const override;
    bool isOperationInProgress() const override { return reading_ || saving_; }
    bool canExecute() const override;
    void requestExecute() override;
    QString closeConfirmTitle() const override {
        return existing_ ? QString("关闭唯一聚集索引设计") : QString("关闭索引视图设计");
    }
    QString closeConfirmMessage(const QString &title) const override {
        return quesail::trText(QString("放弃“%1”尚未保存的索引视图修改并关闭？")).arg(title);
    }
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

signals:
    void activityChanged();
    void applied(const quesail::CatalogNode &);

private:
    quesail::ConnectionProfile profile_;
    quesail::CatalogNode scope_;
    quesail::CatalogNode node_;
    bool existing_ = false;
    quesail::QueryService &service_;
    ObjectProfileProvider authenticate_;
    QString readId_, writeId_;
    quesail::SqlServerIndexedViewState inspection_;
    quesail::SqlServerIndexedViewDraft draft_;
    QStringList keys_;
    QString inspectedSelect_, initialIndexName_, lastTitle_;
    bool reading_ = false, saving_ = false, serviceBusy_ = false, saved_ = false;

    quesail::ui::TextInput *name_ = nullptr;
    SqlEditor *select_ = nullptr;
    quesail::ui::TextInput *index_ = nullptr;
    quesail::ui::Select *columns_ = nullptr;
    quesail::ui::Button *analyze_ = nullptr, *add_ = nullptr, *up_ = nullptr, *down_ = nullptr, *remove_ = nullptr;
    quesail::ui::ObjectList *list_ = nullptr;
    QStandardItemModel *model_ = nullptr;
    SqlReadOnlyView *preview_ = nullptr;
    QLabel *feedback_ = nullptr;
    quesail::ui::PushButton *close_ = nullptr, *accept_ = nullptr;

    void feedbackText(const QString &text, bool error = false);
    void refresh();
    void renderKeys(int selected);
    void moveKey(int direction);
    void updateTitle();
};
