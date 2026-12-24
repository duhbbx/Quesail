#pragma once

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "object_design_pane.hpp"
#include "quesail/cql_indexes.hpp"
#include <QMap>

class SqlReadOnlyView;
namespace quesail { class QueryService; }

class CqlIndexPane final : public ObjectDesignPane {
    Q_OBJECT
public:
    CqlIndexPane(quesail::ConnectionProfile profile,
                 quesail::CatalogNode node,
                 quesail::QueryService &service,
                 ObjectProfileProvider authenticate = {},
                 QWidget *parent = nullptr);
    void focusName();
    void requestLoadColumns();
    void cancelOrClose();
    void setBusy(bool) override;

    QString tabTitle() const override;
    bool hasDraftChanges() const override;
    bool isOperationInProgress() const override { return loading_ || saving_; }
    bool canExecute() const override;
    void requestExecute() override;
    QString closeConfirmTitle() const override { return "关闭索引设计"; }
    QString closeConfirmMessage(const QString &title) const override {
        return quesail::trText(QString("放弃“%1”尚未保存的索引草稿并关闭？")).arg(title);
    }
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

signals:
    void activityChanged();
    void applied(const quesail::CatalogNode &);

private:
    quesail::ConnectionProfile profile_;
    quesail::CatalogNode node_;
    quesail::QueryService &service_;
    ObjectProfileProvider authenticate_;
    QString loadId_, saveId_, lastTitle_;
    quesail::CqlIndexRequest request_;
    QMap<int, QString> partitionFields_;
    QVector<quesail::CatalogNode> loadedColumns_;
    bool loading_ = false, saving_ = false, serviceBusy_ = false, saved_ = false;

    QWidget *formWidget_ = nullptr;
    QWidget *saiOptions_ = nullptr;
    quesail::ui::TextInput *name_ = nullptr;
    quesail::ui::Select *column_ = nullptr, *indexType_ = nullptr, *saiSimilarity_ = nullptr;
    quesail::ui::Select *saiCaseSensitive_ = nullptr, *saiNormalize_ = nullptr, *saiAscii_ = nullptr;
    quesail::ui::Button *reloadColumns_ = nullptr;
    SqlReadOnlyView *preview_ = nullptr;
    QLabel *message_ = nullptr;
    quesail::ui::PushButton *close_ = nullptr, *apply_ = nullptr;

    void applyColumns(const QVector<quesail::CatalogNode> &nodes);
    void rebuild();
    void updateTitle();
};
