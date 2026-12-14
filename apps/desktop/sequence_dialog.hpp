#pragma once
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "object_design_pane.hpp"
#include "quesail/sequence_design.hpp"
#include <QMap>
class SqlReadOnlyView;
class QFormLayout;

class SequencePane final : public ObjectDesignPane {
    Q_OBJECT
  public:
    SequencePane(const quesail::ConnectionProfile &,
                 const quesail::CatalogNode &, bool existing,
                 QWidget *parent = nullptr);
    quesail::CatalogNode desiredNode() const;
    const quesail::SourceDefinition &baseline() const { return baseline_; }
    QString previewSql() const { return sql_; }
    bool changedServer() const { return changed_; }
    bool matchesSequence(const QString &id, const quesail::CatalogNode &target) const;
    void focusName();
    void requestReload();
    void acceptDefinition(const quesail::SourceDefinition &);
    void loadFailed(const QString &);
    void setOperationBusy(bool);
    void setBusy(bool) override;
    void showResult(const quesail::SourceDesignResult &);
    void cancelOrClose();

    QString tabTitle() const override;
    bool hasDraftChanges() const override;
    bool isOperationInProgress() const override { return operationBusy_; }
    bool canExecute() const override;
    void requestExecute() override;
    QString closeConfirmTitle() const override { return "关闭序列设计"; }
    QString closeConfirmMessage(const QString &title) const override {
        return quesail::trText(QString("放弃“%1”尚未保存的序列修改并关闭？")).arg(title);
    }
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

  signals:
    void reloadRequested();
    void executeRequested();
    void cancelRequested();
    void applied(const quesail::CatalogNode &);

  private:
    quesail::ConnectionProfile profile_;
    quesail::SourceDefinition baseline_;
    quesail::CatalogNode node_;
    QJsonObject values_, initialValues_;
    QString initialName_, lastTitle_;
    QString sql_, submittedSql_;
    bool loaded_, operationBusy_ = false, serviceBusy_ = false,
                  rebuilding_ = false, changed_ = false,
                  reloadRequired_ = false;
    quesail::ui::TextInput *name_;
    QWidget *fieldsPanel_;
    QFormLayout *fields_;
    QMap<QString, QWidget *> inputs_;
    SqlReadOnlyView *preview_;
    QLabel *message_;
    quesail::ui::PushButton *execute_, *reload_, *close_, *copy_;
    QJsonObject values() const;
    bool editable() const;
    void rebuildFields();
    void updatePreview();
    void updateTitle();
};
