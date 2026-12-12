#pragma once

#include "quesail/database_types.hpp"
#include "quesail/olap_designer.hpp"

#include <QDialog>
#include <QString>

class QFrame;
class QLabel;
class QStackedWidget;
class QTabBar;
class QTableView;
class SqlReadOnlyView;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * @brief Native OLAP table designer dialog supporting ClickHouse MergeTree family,
 *        Apache Doris, and StarRocks DDL generation with live validation and preview.
 */
class OlapDesignerDialog final : public QDialog {
    Q_OBJECT

public:
    explicit OlapDesignerDialog(quesail::DatabaseKind initialDialect = quesail::DatabaseKind::ClickHouse,
                                QWidget *parent = nullptr);
    ~OlapDesignerDialog() override;

    QString generatedSql() const;

private:
    class ColumnTableModel;
    enum class DialectTab { ClickHouse = 0, Doris = 1, StarRocks = 2 };

    DialectTab currentDialect() const;
    void setDialect(DialectTab dialect);
    void populateClickHouseEngineSelect();
    void populateDorisModelSelect(bool starRocks);
    void updateContextualFieldStates();
    void addColumn();
    void removeSelectedColumn();
    void moveSelectedColumn(int delta);
    void syncKeysFromColumnModel();
    quesail::ClickHouseTableSpec currentClickHouseSpec() const;
    quesail::DorisTableSpec currentDorisSpec() const;
    void refreshPreview();
    void applyValidationBadge(bool valid, int errorCount, const QStringList &errors);

    ColumnTableModel *columnModel_ = nullptr;
    QTabBar *dialectTabs_ = nullptr;
    QStackedWidget *optionsStack_ = nullptr;

    // Common table metadata
    quesail::ui::TextInput *databaseEdit_ = nullptr;
    quesail::ui::TextInput *tableNameEdit_ = nullptr;
    quesail::ui::TextInput *tableCommentEdit_ = nullptr;

    // Column editor controls
    QTableView *columnsTable_ = nullptr;
    quesail::ui::Button *addColumnBtn_ = nullptr;
    quesail::ui::Button *removeColumnBtn_ = nullptr;
    quesail::ui::Button *moveUpBtn_ = nullptr;
    quesail::ui::Button *moveDownBtn_ = nullptr;

    // ClickHouse options
    quesail::ui::Select *chEngineSelect_ = nullptr;
    quesail::ui::TextInput *chOrderByEdit_ = nullptr;
    quesail::ui::TextInput *chPrimaryKeyEdit_ = nullptr;
    quesail::ui::TextInput *chPartitionByEdit_ = nullptr;
    quesail::ui::TextInput *chTtlEdit_ = nullptr;
    quesail::ui::TextInput *chVersionColEdit_ = nullptr;
    quesail::ui::TextInput *chZooPathEdit_ = nullptr;
    quesail::ui::TextInput *chReplicaNameEdit_ = nullptr;
    quesail::ui::TextInput *chSettingsEdit_ = nullptr;

    // Doris / StarRocks options
    quesail::ui::Select *dorisModelSelect_ = nullptr;
    quesail::ui::TextInput *dorisKeyColumnsEdit_ = nullptr;
    quesail::ui::TextInput *dorisPartitionEdit_ = nullptr;
    quesail::ui::CheckBox *dorisRandomCheck_ = nullptr;
    quesail::ui::TextInput *dorisHashColumnsEdit_ = nullptr;
    quesail::ui::NumberInput *dorisBucketsSpin_ = nullptr;
    quesail::ui::NumberInput *dorisReplicationSpin_ = nullptr;

    // Preview & validation
    QLabel *validationBadge_ = nullptr;
    QLabel *validationDetailLabel_ = nullptr;
    SqlReadOnlyView *ddlPreview_ = nullptr;
    QString cachedSql_;

    // Footer buttons
    quesail::ui::PushButton *copySqlBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;
    quesail::ui::PushButton *confirmBtn_ = nullptr;

    bool syncing_ = false;
};
