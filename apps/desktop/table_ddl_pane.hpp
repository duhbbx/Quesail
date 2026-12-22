#pragma once

#include "workspace_pane.hpp"
#include "quesail/object_management.hpp"

class QLabel;
class QToolButton;
class SqlReadOnlyView;

class TableDdlPane final : public WorkspacePane {
    Q_OBJECT
public:
    TableDdlPane(const quesail::ConnectionProfile &profile,
                 const quesail::CatalogNode &node,
                 QWidget *parent = nullptr);

    const quesail::CatalogNode &tableNode() const { return node_; }
    QString requestId() const { return requestId_; }
    bool loading() const { return loading_; }
    bool loaded() const { return loaded_; }
    QString currentSql() const;
    QString tabTitle() const;

    void beginLoading(const QString &requestId);
    void applyDetails(const quesail::CatalogObjectDetails &details);
    void applyError(const QString &message);
    void setBusy(bool busy) override;
    QJsonObject sessionState() const override;

signals:
    void reloadRequested();
    void openInQueryRequested(const QString &sql);
    void editDefinitionRequested(const QString &sql);
    void tableDesignRequested();
    void propertiesRequested();

protected:
    void changeEvent(QEvent *event) override;

private:
    void updateButtons();
    void updateContextText();
    void showNotice(const QString &text);

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode node_;
    QString requestId_;
    QString placeholderKey_;
    QString noticeText_;
    bool loading_ = false;
    bool loaded_ = false;
    bool serviceBusy_ = false;

    QLabel *contextLabel_ = nullptr;
    QToolButton *reload_ = nullptr;
    QToolButton *openInQuery_ = nullptr;
    QToolButton *editDefinition_ = nullptr;
    QToolButton *tableDesign_ = nullptr;
    QToolButton *properties_ = nullptr;
    SqlReadOnlyView *view_ = nullptr;
    QLabel *notice_ = nullptr;
};
